// SPDX-License-Identifier: Apache-2.0
#include <shell/engine/PromptLines.hpp>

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

        [[nodiscard]] std::span<frontend::Diagnostic const> closing() const override
        {
            return _input.closing();
        }

        [[nodiscard]] std::optional<frontend::SourceRange> notRun() const override { return _input.notRun(); }

        [[nodiscard]] bool hasEndedWell() const override { return _input.hasEndedWell(); }

        [[nodiscard]] std::expected<std::optional<frontend::PromptPart>, std::vector<frontend::Diagnostic>>
        next(PartEnd previous, std::filesystem::path const& folder) override
        {
            return _input.next(previous, folder);
        }

      private:
        frontend::PromptInput _input;
    };

    /// See treesOf().
    class FrontEndConfig final: public ResolvedConfig
    {
      public:
        explicit FrontEndConfig(frontend::PromptConfig config): _config { std::move(config) } {}

        [[nodiscard]] std::span<frontend::NeededFile const> files() const override { return _config.files(); }

        [[nodiscard]] std::expected<std::vector<frontend::DefinedName>, std::string> definedNames()
            const override
        {
            return _config.definedNames();
        }

        [[nodiscard]] std::unique_ptr<InputTrees> read(frontend::Layer layer) const override
        {
            return std::make_unique<FrontEndInput>(_config.read(layer));
        }

      private:
        frontend::PromptConfig _config;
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
            return _frontEnd->resolveConfig(path).transform(
                [](frontend::PromptConfig config) -> std::unique_ptr<ResolvedConfig> {
                    return std::make_unique<FrontEndConfig>(std::move(config));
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

void PromptLines::forgetEarlierPress()
{
    if (_depth == 0 && !_isFollowing)
        _engine->forgetInterrupt();
}

void PromptLines::expectLine()
{
    forgetEarlierPress();
    _isLineExpected = true;
}

PromptLines::Result PromptLines::runLine(std::string const& source)
{
    // Before it is read, which takes a moment: from now on, Ctrl-C is meant for this line.
    if (!std::exchange(_isLineExpected, false))
        forgetEarlierPress();
    auto const input = _trees->readLine(source, folder());
    return run(*input, { .file = {}, .text = source }, Ending::CanFollow);
}

PromptLines::Result PromptLines::runFile(std::string const& source,
                                         std::filesystem::path const& path,
                                         frontend::SessionFile kind,
                                         frontend::Layer layer)
{
    forgetEarlierPress();
    _files.push_back(_requests->identityOf(path));
    auto const result = run(*readFile(source, path, kind, layer),
                            { .file = frontend::pathForMessage(path), .text = source },
                            Ending::IsMissing);
    _files.pop_back();
    return result;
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
    forgetEarlierPress();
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

    // Such as from the function that makes the prompt. Nobody has typed that.
    if (_depth == 0 && !_isFollowing)
        std::ignore = _requests->take();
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
        {
            show(input.closing(), source);
            if (result.end == PartEnd::Failed && input.hasEndedWell())
            {
                _engine->setLastExitCode(EXIT_SUCCESS);
                result.exitCode = EXIT_SUCCESS;
                result.end = PartEnd::Succeeded;
                result.stop.reset();
            }
            if (auto const rest = input.notRun(); rest && result.stop)
            {
                auto& skipped = result.stop->skipped;
                skipped = { .first = skipped ? skipped->first : rest->line, .last = rest->endLine };
            }
            return result;
        }

        auto const& [session, layer, range, tree, modules, notices, effects] = **part;
        show(notices, source);
        _isRunningTyped = ending == Ending::CanFollow;
        auto const outcome = _engine->run(tree, modules, layer);
        _isRunningTyped = false;
        show(outcome.message, outcome.place);
        show(outcome.closing);
        result.exitCode = outcome.exitCode;
        result.end = partEndOf(outcome.kind);
        if (outcome.kind == Outcome::Kind::Exited)
            result.shellExit = outcome.exitCode;
        if (!tree.fileName().empty())
            result.stop = stopPlaceOf(tree, outcome);
        _engine->release(_trees->finished(session, outcome.counted, result.end));
        if (auto stop = runRequested(result); stop && !tree.fileName().empty())
        {
            // The statement that has asked for the file is the last one of its part.
            auto const line = tree.expr(tree.main().statements.back()).range.line;
            stop->at = { .first = line, .last = line };
            stop->skipped.reset();
            result.stop = std::move(stop);
        }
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

std::optional<StopPlace> PromptLines::runRequested(Result& result)
{
    // Taken before any runs, as they can ask for more.
    auto const files = _requests->take();
    if (result.end != PartEnd::Succeeded)
        return std::nullopt;
    auto stop = std::optional<StopPlace> {};
    for (auto const& file: files)
    {
        if (auto const circle = circleOf(file); !circle.empty())
            return fail(result, std::format("source: a file cannot run itself: {}", circle));
        if (_depth == DeepestSource)
            return fail(result, std::format("source: more than {} files run each other", DeepestSource));
        ++_depth;
        auto const ended =
            runFile(file.text, file.path, frontend::SessionFile::Sourced, frontend::Layer::Prompt);
        --_depth;
        result.exitCode = ended.exitCode;
        result.end = ended.end;
        result.shellExit = ended.shellExit;
        stop.reset();
        if (result.end != PartEnd::Succeeded && !result.shellExit)
            // What is wrong with a file that has a mistake was shown.
            stop = StopPlace { .at = {},
                               .skipped = std::nullopt,
                               .reason = ended.stop
                                             ? describeStop(frontend::pathForMessage(file.path.filename()),
                                                            *ended.stop)
                                             : std::string {},
                               .cause = ended.stop ? ended.stop->cause : StopCause::Other };
        if (result.end == PartEnd::Stopped)
            return stop;
    }
    return stop;
}

std::string PromptLines::circleOf(SourcedFile const& file) const
{
    auto const identity = _requests->identityOf(file.path);
    auto const start = std::ranges::find(_files, identity);
    if (start == _files.end())
        return {};
    auto circle = std::string {};
    for (auto const& each: std::ranges::subrange(start, _files.end()))
        circle += frontend::pathForMessage(each.filename()) + " -> ";
    return circle + frontend::pathForMessage(identity.filename());
}

StopPlace PromptLines::fail(Result& result, std::string_view message)
{
    _messages->show(message);
    _engine->setLastExitCode(EXIT_FAILURE);
    result.exitCode = EXIT_FAILURE;
    result.end = PartEnd::Failed;
    return { .at = {}, .skipped = std::nullopt, .reason = {}, .cause = StopCause::Other };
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
    // A place in a module that a line imports has no session.
    auto const source = _trees->sourceOf(place->session.empty() ? place->file : place->session);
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
