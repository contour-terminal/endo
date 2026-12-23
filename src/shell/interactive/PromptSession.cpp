// SPDX-License-Identifier: Apache-2.0
#include <shell/SixelCapability.hpp>
#include <shell/TTY.hpp>
#include <shell/engine/CommandsWithoutShell.hpp>
#include <shell/engine/Engine.hpp>
#include <shell/engine/ProcessHost.hpp>
#include <shell/engine/PromptLines.hpp>
#include <shell/engine/SourceRequests.hpp>
#include <shell/engine/TerminalDisplay.hpp>
#include <shell/engine/TerminalSurroundings.hpp>
#include <shell/interactive/PromptSession.hpp>
#include <shell/output/MistakeFormatter.hpp>
#include <shell/output/TableOutput.hpp>
#include <shell/ui/SyntaxHighlighter.hpp>

#include <core/platform/FileSystem.hpp>

#include <cstdlib>
#include <optional>
#include <string_view>
#include <tuple>
#include <utility>

#include <commands/Jobs.hpp>
#include <commands/NativeTerminal.hpp>
#include <commands/Pipeline.hpp>
#include <commands/PromptCommands.hpp>
#include <frontend/Diagnostic.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/prompt/Prompt.hpp>
#include <program/System.hpp>

namespace endo::interactive
{

namespace
{
    LineColors colorsOf(TTY const& tty, core::Environment const& variables)
    {
        auto const isWithout = !variables.get("NO_COLOR").value_or("").empty();
        if (!tty.isStderrTerminal() || isWithout)
            return {};
        return &highlightColors;
    }
} // namespace

/// Each member refers to some before it.
struct PromptSession::State
{
    explicit State(Parts const& parts):
        directory { &parts.workingDirectory },
        sixel { parts.tty, parts.variables },
        system { engine::surroundingsOf(parts.tty, sixel, parts.variables, parts.workingDirectory, {}) },
        services { system.services() },
        host { services.standard },
        jobTerminal { commands::nativeJobTerminal(services.standard.input) },
        jobs { services.processes, jobTerminal.get() },
        requests { services.files, services.workingDirectory },
        shellCommands { requests },
        display { parts.tty, services.highlighters, [] { return ListingSettings {}; } },
        messages { host, colorsOf(parts.tty, services.environment) },
        frontEnd { frontend::Catalogue::builtIn(), services.files, {} },
        trees { engine::treesOf(frontEnd) }
    {
        services.noteInterrupt = &engine::notePress;
        services.jobs = &jobs;
        services.promptCommands = &shellCommands;
    }

    core::platform::WorkingDirectory const* directory; ///< Never null.
    TerminalSixelCapability sixel;
    program::System system;
    commands::Services services;
    engine::ProcessHost host;
    std::unique_ptr<commands::JobTerminal> jobTerminal; ///< Null if jobs cannot be stopped here.
    commands::Jobs jobs;
    engine::SourceRequests requests;
    engine::CommandsWithoutShell shellCommands;
    engine::TerminalDisplay display;
    engine::TerminalMessages messages;
    frontend::PromptFrontEnd frontEnd;
    std::unique_ptr<engine::PromptTrees> trees;
    std::optional<engine::Engine> engine;     ///< Set by create().
    std::optional<engine::PromptLines> lines; ///< Set by create().
    int lastExitCode = 0;
};

std::expected<std::unique_ptr<PromptSession>, std::string> PromptSession::create(Parts const& parts)
{
    auto state = std::make_unique<State>(parts);
    auto engine = engine::Engine::create({ .host = state->host,
                                           .library = state->system.library(),
                                           .services = state->services,
                                           .display = &state->display });
    if (!engine)
        return std::unexpected { std::move(engine.error()) };
    state->engine.emplace(*std::move(engine));
    state->lines.emplace(
        *state->engine, *state->trees, parts.workingDirectory, state->messages, state->requests);
    return std::unique_ptr<PromptSession> { new PromptSession { std::move(state) } };
}

PromptSession::PromptSession(std::unique_ptr<State> state) noexcept: _state { std::move(state) }
{
}

PromptSession::~PromptSession() = default;

std::optional<int> PromptSession::start()
{
    return std::nullopt;
}

PromptLook PromptSession::look()
{
    auto const folder = _state->directory->currentDirectory().generic_u8string();
    return { .directory = { folder.begin(), folder.end() }, .lastExitCode = _state->lastExitCode };
}

std::vector<std::string> PromptSession::takeNews()
{
    auto news = std::vector<std::string> {};
    for (auto const& job: _state->jobs.takeNews())
        news.push_back(frontend::printable(commands::describeJob(job)));
    return news;
}

LineResult PromptSession::run(std::string const& line)
{
    auto result = _state->lines->runLine(line);
    if (result.status == frontend::InputStatus::Incomplete)
    {
        _state->lines->refuseIncomplete(line);
        result.exitCode = EXIT_FAILURE;
    }
    std::ignore = _state->host.flush();
    if (result.status != frontend::InputStatus::Empty)
        _state->lastExitCode = result.exitCode;
    return { .outcome = { .status = _state->lastExitCode, .signal = std::nullopt },
             .shellExit = result.shellExit,
             .memory = line.starts_with(' ') ? LineMemory::Forgotten : LineMemory::Kept };
}

void PromptSession::setColorScheme(core::tui::ColorScheme /*scheme*/)
{
    // Nothing here has colors that depend on it yet; the properties of the prompt will.
}

TerminalState PromptSession::terminal() const
{
    return TerminalState::Present;
}

void PromptSession::end(TerminalState /*terminal*/)
{
    _state->lines->leaveAll();
    std::ignore = _state->host.flush();
}

} // namespace endo::interactive
