// SPDX-License-Identifier: Apache-2.0
#include <shell/engine/PromptLines.hpp>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <format>
#include <tuple>
#include <utility>
#include <variant>

#include <commands/SystemText.hpp>
#include <frontend/check/Modules.hpp>
#include <frontend/prompt/Prompt.hpp>

namespace endo::engine
{

using frontend::InputStatus;
using frontend::PartEnd;

namespace
{
    /// See treesOf().
    class FrontEndInput final: public InputTrees
    {
      public:
        explicit FrontEndInput(frontend::PromptInput input): _input { std::move(input) } {}

        [[nodiscard]] InputStatus status() const override { return _input.status(); }

        [[nodiscard]] std::span<frontend::Diagnostic const> diagnostics() const override
        {
            return _input.diagnostics();
        }

        [[nodiscard]] std::span<frontend::LeftOutStatement const> leftOut() const override
        {
            return _input.leftOut();
        }

        /// @return See frontend::PromptInput::neededFiles().
        [[nodiscard]] std::span<frontend::NeededFile const> neededFiles() const
        {
            return _input.neededFiles();
        }

        [[nodiscard]] std::expected<std::optional<frontend::PromptPart>, std::vector<frontend::Diagnostic>>
        next(PartEnd previous, std::filesystem::path const& folder) override
        {
            return _input.next(previous, folder);
        }

      private:
        frontend::PromptInput _input;
    };

    /// Stands for a config that is not the one that was resolved.
    class ChangedInput final: public InputTrees
    {
      public:
        explicit ChangedInput(std::filesystem::path const& path):
            _diagnostics { frontend::Diagnostic { .message = "it has changed while it was read",
                                                  .file = frontend::pathForMessage(path),
                                                  .range = {},
                                                  .hint = {} } }
        {
        }

        [[nodiscard]] InputStatus status() const override { return InputStatus::Faulty; }

        [[nodiscard]] std::span<frontend::Diagnostic const> diagnostics() const override
        {
            return _diagnostics;
        }

        [[nodiscard]] std::span<frontend::LeftOutStatement const> leftOut() const override { return {}; }

        [[nodiscard]] std::expected<std::optional<frontend::PromptPart>, std::vector<frontend::Diagnostic>>
        next(PartEnd /*previous*/, std::filesystem::path const& /*folder*/) override
        {
            return std::nullopt;
        }

      private:
        std::array<frontend::Diagnostic, 1> _diagnostics;
    };

    /// See treesOf(). The front end reads the modules a second time in readFile(), so this compares them.
    class FrontEndConfig final: public ResolvedConfig
    {
      public:
        /// @param frontEnd The front end; must outlive this object.
        /// @param files The config and its modules, at least one.
        FrontEndConfig(frontend::PromptFrontEnd& frontEnd, std::vector<frontend::NeededFile> files):
            _frontEnd { &frontEnd }, _files { std::move(files) }
        {
        }

        [[nodiscard]] std::span<frontend::NeededFile const> files() const override { return _files; }

        [[nodiscard]] std::expected<std::vector<frontend::DefinedName>, std::string> definedNames()
            const override
        {
            return _frontEnd->definedNames(_files);
        }

        [[nodiscard]] std::unique_ptr<InputTrees> read(frontend::Layer layer) const override
        {
            auto const& [path, text] = _files.front();
            auto input = std::make_unique<FrontEndInput>(
                _frontEnd->readFile(text, path, frontend::SessionFile::DirectoryConfig, layer));
            auto const isSame = [](frontend::NeededFile const& one, frontend::NeededFile const& other) {
                return one.path == other.path && one.text == other.text;
            };
            if (canRun(input->status()) && !std::ranges::equal(input->neededFiles(), _files, isSame))
                return std::make_unique<ChangedInput>(path);
            return input;
        }

      private:
        frontend::PromptFrontEnd* _frontEnd; ///< Never null.
        std::vector<frontend::NeededFile> _files;
    };

    /// See treesOf().
    class FrontEndTrees final: public PromptTrees
    {
      public:
        explicit FrontEndTrees(frontend::PromptFrontEnd& frontEnd) noexcept: _frontEnd { &frontEnd } {}

        [[nodiscard]] std::unique_ptr<InputTrees> readLine(std::string source,
                                                           std::filesystem::path const& folder) override
        {
            return std::make_unique<FrontEndInput>(_frontEnd->readLine(std::move(source), folder));
        }

        [[nodiscard]] std::unique_ptr<InputTrees> readFile(std::string source,
                                                           std::filesystem::path const& path,
                                                           frontend::SessionFile kind,
                                                           frontend::Layer layer) override
        {
            return std::make_unique<FrontEndInput>(_frontEnd->readFile(std::move(source), path, kind, layer));
        }

        [[nodiscard]] std::vector<frontend::ReleasedDefinition> finished(
            std::string_view session,
            std::optional<std::vector<typedtree::BindingId>> const& counted,
            PartEnd end) override
        {
            return _frontEnd->finished(session, counted, end);
        }

        [[nodiscard]] std::optional<frontend::PromptSource> sourceOf(std::string_view session) const override
        {
            return _frontEnd->sourceOf(session);
        }

        [[nodiscard]] frontend::Layer openLayer() override { return _frontEnd->openLayer(); }

        [[nodiscard]] std::vector<frontend::ReleasedDefinition> closeLayer(frontend::Layer layer) override
        {
            return _frontEnd->closeLayer(layer);
        }

        [[nodiscard]] std::expected<std::unique_ptr<ResolvedConfig>, std::string> resolveConfig(
            std::filesystem::path const& path) override
        {
            return _frontEnd->configFiles(path).and_then(
                [&](std::vector<frontend::NeededFile> files)
                    -> std::expected<std::unique_ptr<ResolvedConfig>, std::string> {
                    if (files.empty())
                        return std::unexpected { std::string { "it has no text" } };
                    return std::make_unique<FrontEndConfig>(*_frontEnd, std::move(files));
                });
        }

      private:
        frontend::PromptFrontEnd* _frontEnd;
    };

    PartEnd partEndOf(Outcome::Kind kind)
    {
        switch (kind)
        {
            case Outcome::Kind::Completed: return PartEnd::Succeeded;
            case Outcome::Kind::Failed:
            case Outcome::Kind::CheckFailed: return PartEnd::Failed;
            case Outcome::Kind::Exited:
            case Outcome::Kind::Cancelled:
            case Outcome::Kind::Abandoned: break;
        }
        return PartEnd::Stopped;
    }
} // namespace

std::unique_ptr<PromptTrees> treesOf(frontend::PromptFrontEnd& frontEnd)
{
    return std::make_unique<FrontEndTrees>(frontEnd);
}

PromptLines::Result PromptLines::runLine(std::string const& source)
{
    auto const input = _trees->readLine(source, folder());
    return run(*input, { .file = {}, .text = source }, Ending::CanFollow);
}

PromptLines::Result PromptLines::runFile(std::string const& source,
                                         std::filesystem::path const& path,
                                         frontend::SessionFile kind,
                                         frontend::Layer layer)
{
    return runRead(*readFile(source, path, kind, layer),
                   { .file = frontend::pathForMessage(path), .text = source });
}

std::unique_ptr<InputTrees> PromptLines::readFile(std::string const& source,
                                                  std::filesystem::path const& path,
                                                  frontend::SessionFile kind,
                                                  frontend::Layer layer)
{
    return _trees->readFile(source, path, kind, layer);
}

PromptLines::Result PromptLines::runRead(InputTrees& input, frontend::PromptSource const& source)
{
    return run(input, source, Ending::IsMissing);
}

void PromptLines::refuseIncomplete(std::string const& source)
{
    auto const input = _trees->readLine(source, folder());
    show(input->diagnostics(), { .file = {}, .text = source });
    _engine->setLastExitCode(EXIT_FAILURE);
}

PromptLines::Result PromptLines::run(InputTrees& input, frontend::PromptSource const& source, Ending ending)
{
    auto const status = input.status();
    if (status == InputStatus::Incomplete && ending == Ending::CanFollow)
        return { .status = status };
    show(input.diagnostics(), source);
    if (status == InputStatus::Empty)
        return { .status = status };
    if (!canRun(status))
    {
        _engine->setLastExitCode(EXIT_FAILURE);
        return { .status = status, .exitCode = EXIT_FAILURE, .end = PartEnd::Failed };
    }

    // One from before was not meant for this line. One between two parts is meant for the second.
    if (_depth == 0 && !_isFollowing)
    {
        _engine->forgetInterrupt();
        // Such as from the function that makes the prompt. Nobody has typed that.
        std::ignore = _requests->take();
    }
    auto result = Result { .status = status };
    while (true)
    {
        auto const part = input.next(result.end, folder());
        if (!part)
        {
            show(part.error(), source);
            _engine->setLastExitCode(EXIT_FAILURE);
            result.exitCode = EXIT_FAILURE;
            result.end = PartEnd::Failed;
            continue;
        }
        if (!*part)
            return result;

        auto const& [session, layer, range, tree, modules, notices] = **part;
        show(notices, source);
        auto const outcome = _engine->run(tree, modules, layer);
        show(outcome.message, outcome.place);
        show(outcome.closing);
        result.exitCode = outcome.exitCode;
        result.end = partEndOf(outcome.kind);
        if (outcome.kind == Outcome::Kind::Exited)
            result.shellExit = outcome.exitCode;
        if (!tree.fileName().empty())
            result.stop = stopPlaceOf(tree, outcome);
        _engine->release(_trees->finished(session, outcome.counted, result.end));
        runRequested(result);
        follow(result);
    }
}

void PromptLines::follow(Result& result)
{
    if (_follower == nullptr || _isFollowing || result.shellExit)
        return;
    _isFollowing = true;
    _follower->follow(*this, result);
    _isFollowing = false;
    if (result.shellExit)
        result.end = PartEnd::Stopped;
}

void PromptLines::runRequested(Result& result)
{
    // Taken before any runs, as they can ask for more.
    auto const files = _requests->take();
    if (result.end != PartEnd::Succeeded)
        return;
    for (auto const& [path, text]: files)
    {
        if (_depth == DeepestSource)
        {
            _messages->show(std::format("source: more than {} files run each other", DeepestSource));
            _engine->setLastExitCode(EXIT_FAILURE);
            result.exitCode = EXIT_FAILURE;
            result.end = PartEnd::Failed;
            return;
        }
        ++_depth;
        auto const ended = runFile(text, path, frontend::SessionFile::Sourced, frontend::Layer::Prompt);
        --_depth;
        result.exitCode = ended.exitCode;
        result.end = ended.end;
        result.shellExit = ended.shellExit;
        if (result.end == PartEnd::Stopped)
            return;
    }
}

void PromptLines::show(std::span<frontend::Diagnostic const> diagnostics,
                       frontend::PromptSource const& source)
{
    // One can also be about an imported module, whose text is not known here.
    for (auto const& diagnostic: diagnostics)
    {
        auto const isHere = diagnostic.file.empty() || diagnostic.file == source.file;
        _messages->show(diagnostic, isHere ? std::string_view { source.text } : std::string_view {});
    }
}

void PromptLines::show(std::string const& message, std::optional<FailurePlace> const& place)
{
    if (message.empty())
        return;
    if (!place)
    {
        _messages->show(message);
        return;
    }
    auto const source = _trees->sourceOf(place->session);
    _messages->show({ .severity = frontend::Severity::Error,
                      .message = message,
                      .file = place->file,
                      .range = place->range,
                      .hint = {} },
                    source ? source->text : std::string {});
}

void PromptLines::show(std::span<ClosingFailure const> failures)
{
    for (auto const& [message, place]: failures)
        show(message, place);
}

void PromptLines::leaveAll()
{
    show(_engine->leaveAll());
}

int PromptLines::runInput(LineSource const& readLine, frontend::PromptFeed& feed, runtime::Host& host)
{
    auto exitCode = EXIT_SUCCESS;
    auto shellExit = std::optional<int> {};
    auto const runWhatIsWhole = [&] {
        while (auto const item = shellExit ? std::nullopt : feed.next())
        {
            if (auto const* const notice = std::get_if<frontend::FeedNotice>(&*item))
            {
                _messages->show(notice->message);
                continue;
            }
            auto const& text = std::get<frontend::FeedText>(*item).text;
            auto const result = runLine(text);
            if (result.status == InputStatus::Incomplete)
                refuseIncomplete(text);
            // Also for what follows outside of the shell, such as somebody who reads along.
            std::ignore = host.flush();
            if (result.status != InputStatus::Empty)
                exitCode = result.status == InputStatus::Incomplete ? EXIT_FAILURE : result.exitCode;
            shellExit = result.shellExit;
        }
    };
    while (!shellExit)
    {
        auto line = readLine();
        if (!line)
        {
            _messages->show("endo: the input cannot be read");
            shellExit = EXIT_FAILURE;
            break;
        }
        if (line->empty())
            break;
        for (auto const end: { '\n', '\r' })
            if (line->ends_with(end))
                line->pop_back();
        feed.add(*std::move(line));
        runWhatIsWhole();
    }
    feed.end();
    runWhatIsWhole();
    leaveAll();
    std::ignore = host.flush();
    return shellExit.value_or(exitCode);
}

std::filesystem::path PromptLines::folder() const
{
    return commands::currentDirectory(*_directory).value_or(std::filesystem::path {});
}

} // namespace endo::engine
