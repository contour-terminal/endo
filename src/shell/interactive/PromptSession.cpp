// SPDX-License-Identifier: Apache-2.0
#include <shell/SixelCapability.hpp>
#include <shell/TTY.hpp>
#include <shell/engine/CommandsWithoutShell.hpp>
#include <shell/engine/ConfigTrust.hpp>
#include <shell/engine/Engine.hpp>
#include <shell/engine/ProcessHost.hpp>
#include <shell/engine/PromptLines.hpp>
#include <shell/engine/SessionFiles.hpp>
#include <shell/engine/SourceRequests.hpp>
#include <shell/engine/TerminalDisplay.hpp>
#include <shell/engine/TerminalSurroundings.hpp>
#include <shell/interactive/PromptSession.hpp>
#include <shell/interactive/ShellVariables.hpp>
#include <shell/output/MistakeFormatter.hpp>
#include <shell/output/TableOutput.hpp>
#include <shell/ui/SyntaxHighlighter.hpp>

#include <core/platform/FileSystem.hpp>

#include <algorithm>
#include <cstdlib>
#include <functional>
#include <optional>
#include <span>
#include <string_view>
#include <tuple>
#include <utility>

#include <commands/Jobs.hpp>
#include <commands/NativeTerminal.hpp>
#include <commands/Pipeline.hpp>
#include <commands/PromptCommands.hpp>
#include <commands/Reader.hpp>
#include <frontend/Diagnostic.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/prompt/Prompt.hpp>
#include <frontend/prompt/PromptScope.hpp>
#include <program/System.hpp>

namespace endo::interactive
{

namespace
{
    LineColors colorsOf(TTY const& tty, core::Environment const& variables)
    {
        auto const isWithout = !variables.get("NO_COLOR").value_or("").empty();
        return tty.isStderrTerminal() && !isWithout ? LineColors { &highlightColors } : LineColors {};
    }

    /// @param scope The names in scope.
    /// @return Whether the user has defined a function of this name at the prompt.
    bool isOwnFunction(frontend::PromptScope const& scope, std::string_view name)
    {
        return std::ranges::any_of(scope.names(), [&](frontend::VisibleName const& each) {
            return each.name == name && each.layer == frontend::Layer::Prompt && each.type.contains("->");
        });
    }

    /// The commands that need more than an engine, as far as there is something behind them.
    class SessionCommands final: public commands::PromptCommands
    {
      public:
        using Answer = std::expected<std::string, commands::CommandError>;
        using Dirconfig = std::function<Answer(std::span<std::string const>)>;

        /// @param requests Notes the files of `source`; must outlive this object.
        /// @param dirconfig Does the work of `dirconfig`.
        SessionCommands(engine::SourceRequests& requests, Dirconfig dirconfig):
            _others { requests }, _dirconfig { std::move(dirconfig) }
        {
        }

        [[nodiscard]] Answer run(commands::PromptRequest request,
                                 std::span<std::string const> arguments) override
        {
            return request == commands::PromptRequest::DirectoryConfig ? _dirconfig(arguments)
                                                                       : _others.run(request, arguments);
        }

        void setUserVariable(std::string_view /*name*/, std::string_view /*value*/) override {}

      private:
        engine::CommandsWithoutShell _others;
        Dirconfig _dirconfig;
    };
} // namespace

/// Each member refers to some before it.
struct PromptSession::State
{
    explicit State(Parts const& parts):
        tty { &parts.tty },
        variables { &parts.variables },
        directory { &parts.workingDirectory },
        sixel { parts.tty, parts.variables },
        system { engine::surroundingsOf(parts.tty, sixel, parts.variables, parts.workingDirectory, {}) },
        services { system.services() },
        host { services.standard },
        jobTerminal { commands::nativeJobTerminal(services.standard.input) },
        jobs { services.processes, jobTerminal.get() },
        requests { services.files, services.workingDirectory },
        shellCommands { requests,
                        [this](std::span<std::string const> arguments) {
                            return sessionFiles->runDirconfig(arguments);
                        } },
        trust { services.files, parts.trustFolder },
        display { parts.tty, services.highlighters, [] { return ListingSettings {}; } },
        messages { host, colorsOf(parts.tty, services.environment) },
        frontEnd { frontend::Catalogue::builtIn(), services.files, parts.moduleFolders },
        trees { engine::treesOf(frontEnd) }
    {
        services.noteInterrupt = &engine::notePress;
        services.jobs = &jobs;
        services.promptCommands = &shellCommands;
    }

    /// Shows a question and reads the answer, see SessionFiles::Parts::ask.
    std::optional<std::string> ask(std::string_view text)
    {
        if (!tty->isTerminal() || engine::hasHungUp())
            return std::nullopt;
        std::ignore = host.write(runtime::Stream::Output, text);
        std::ignore = host.flush();
        auto answer = commands::readSingleLine(
            services.standard.input, [this] { return host.takeInterrupt() == runtime::CtrlC::Pressed; });
        if (!answer)
            return std::string {};
        if (answer->ends_with('\n'))
            answer->pop_back();
        return *std::move(answer);
    }

    TTY const* tty;                                    ///< Never null.
    core::platform::ProcessEnvironment* variables;     ///< Never null.
    core::platform::WorkingDirectory const* directory; ///< Never null.
    TerminalSixelCapability sixel;
    program::System system;
    commands::Services services;
    engine::ProcessHost host;
    std::unique_ptr<commands::JobTerminal> jobTerminal; ///< Null if jobs cannot be stopped here.
    commands::Jobs jobs;
    engine::SourceRequests requests;
    SessionCommands shellCommands;
    engine::TrustFolder trust;
    engine::TerminalDisplay display;
    engine::TerminalMessages messages;
    frontend::PromptFrontEnd frontEnd;
    std::unique_ptr<engine::PromptTrees> trees;
    std::optional<engine::Engine> engine;             ///< Set by create().
    std::optional<engine::SessionFiles> sessionFiles; ///< Set by create().
    std::optional<engine::PromptLines> lines;         ///< Set by create().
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
    state->sessionFiles.emplace(
        engine::SessionFiles::Parts {
            .engine = *state->engine,
            .trees = *state->trees,
            .trust = state->trust,
            .files = state->services.files,
            .directory = parts.workingDirectory,
            .requests = state->requests,
            .messages = state->messages,
            .isTaken =
                [self = state.get()](std::string_view name) {
                    return engine::isCommand(name, *self->variables, self->services.files)
                           || isOwnFunction(self->frontEnd.scope(), name);
                },
            .ask = [self = state.get()](std::string_view text) { return self->ask(text); },
        },
        parts.places);
    state->lines.emplace(*state->engine,
                         *state->trees,
                         parts.workingDirectory,
                         state->messages,
                         state->requests,
                         &*state->sessionFiles);
    return std::unique_ptr<PromptSession> { new PromptSession { std::move(state) } };
}

PromptSession::PromptSession(std::unique_ptr<State> state) noexcept: _state { std::move(state) }
{
}

PromptSession::~PromptSession() = default;

std::optional<int> PromptSession::start()
{
    auto const exitCode = _state->sessionFiles->start(*_state->lines);
    std::ignore = _state->host.flush();
    return exitCode;
}

PromptLook PromptSession::look()
{
    if (auto const size = _state->tty->getSize())
        setTerminalSize(*_state->variables, *size);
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
    std::ignore = _state->jobs.takeSignaledEnd();
    auto result = _state->lines->runLine(line);
    if (result.status == frontend::InputStatus::Incomplete)
    {
        _state->lines->refuseIncomplete(line);
        result.exitCode = EXIT_FAILURE;
    }
    std::ignore = _state->host.flush();
    if (result.status != frontend::InputStatus::Empty)
        _state->lastExitCode = result.exitCode;
    auto outcome =
        shellintegration::CommandOutcome { .status = _state->lastExitCode, .signal = std::nullopt };
    // Only if the line has ended with it: something else can have run behind that program.
    if (auto const end = _state->jobs.takeSignaledEnd(); end && end->code == outcome.status)
    {
        outcome.signal = end->signal;
        outcome.stopped = end->isStopped;
    }
    return { .outcome = outcome,
             .shellExit = result.shellExit,
             .memory = line.starts_with(' ') ? LineMemory::Forgotten : LineMemory::Kept };
}

void PromptSession::setColorScheme(core::tui::ColorScheme /*scheme*/)
{
    // Nothing here has colors that depend on it yet; the properties of the prompt will.
}

TerminalState PromptSession::terminal() const
{
    return engine::hasHungUp() ? TerminalState::Gone : TerminalState::Present;
}

void PromptSession::end(TerminalState terminal)
{
    if (terminal == TerminalState::Gone && engine::hasHungUp())
    {
        _state->jobs.hangUp();
        // A program that did not want to end has used it up.
        engine::renewClosingPatience();
    }
    _state->lines->leaveAll();
    std::ignore = _state->host.flush();
}

} // namespace endo::interactive
