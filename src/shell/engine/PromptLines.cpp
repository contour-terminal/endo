// SPDX-License-Identifier: Apache-2.0
#include <shell/engine/PromptLines.hpp>

#include <cstdlib>
#include <utility>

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

        [[nodiscard]] std::expected<std::optional<frontend::PromptPart>, std::vector<frontend::Diagnostic>>
        next(PartEnd previous, std::filesystem::path const& folder) override
        {
            return _input.next(previous, folder);
        }

      private:
        frontend::PromptInput _input;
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

PromptLines::Result PromptLines::runLine(std::string source)
{
    auto const input = _trees->readLine(source, folder());
    return run(*input, { .file = {}, .text = std::move(source) }, Ending::CanFollow);
}

PromptLines::Result PromptLines::runFile(std::string source,
                                         std::filesystem::path const& path,
                                         frontend::SessionFile kind,
                                         frontend::Layer layer)
{
    auto const input = _trees->readFile(source, path, kind, layer);
    return run(*input, { .file = path.generic_string(), .text = std::move(source) }, Ending::IsMissing);
}

void PromptLines::refuseIncomplete(std::string source)
{
    auto const input = _trees->readLine(source, folder());
    show(input->diagnostics(), { .file = {}, .text = std::move(source) });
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
    if (status != InputStatus::Ready)
    {
        _engine->setLastExitCode(EXIT_FAILURE);
        return { .status = status, .exitCode = EXIT_FAILURE, .end = PartEnd::Failed };
    }

    // One from before was not meant for this line. One between two parts is meant for the second.
    _engine->forgetInterrupt();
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
        show(outcome);
        result.exitCode = outcome.exitCode;
        result.end = partEndOf(outcome.kind);
        if (outcome.kind == Outcome::Kind::Exited)
            result.shellExit = outcome.exitCode;
        _engine->release(_trees->finished(session, outcome.counted, result.end));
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

void PromptLines::show(Outcome const& outcome)
{
    if (outcome.message.empty())
        return;
    if (!outcome.place)
    {
        _messages->show(outcome.message);
        return;
    }
    auto const& place = *outcome.place;
    auto const source = _trees->sourceOf(place.session);
    _messages->show({ .severity = frontend::Severity::Error,
                      .message = outcome.message,
                      .file = place.file,
                      .range = place.range,
                      .hint = {} },
                    source ? source->text : std::string {});
}

std::filesystem::path PromptLines::folder() const
{
    return _directory->currentDirectory();
}

} // namespace endo::engine
