// SPDX-License-Identifier: Apache-2.0
#include <shell/ShellIntegration.hpp>
#include <shell/SixelCapability.hpp>
#include <shell/TTY.hpp>
#include <shell/engine/ConfigTrust.hpp>
#include <shell/engine/Engine.hpp>
#include <shell/engine/ProcessHost.hpp>
#include <shell/engine/PromptCommandsOfShell.hpp>
#include <shell/engine/PromptLineReader.hpp>
#include <shell/engine/PromptLines.hpp>
#include <shell/engine/SessionFiles.hpp>
#include <shell/engine/SettingsOfShell.hpp>
#include <shell/engine/ShellCommandWords.hpp>
#include <shell/engine/SourceRequests.hpp>
#include <shell/engine/StrictLineLanguage.hpp>
#include <shell/engine/TerminalDisplay.hpp>
#include <shell/engine/TerminalSurroundings.hpp>
#include <shell/history/PersistentHistory.hpp>
#include <shell/interactive/InterruptKey.hpp>
#include <shell/interactive/PromptSession.hpp>
#include <shell/interactive/ShellVariables.hpp>
#include <shell/output/MistakeFormatter.hpp>
#include <shell/output/TableOutput.hpp>
#include <shell/ui/SyntaxHighlighter.hpp>

#include <core/platform/FileSystem.hpp>
#include <core/platform/PathUtils.hpp>
#include <core/tui/GenericSyntaxHighlighter.hpp>
#include <core/tui/KeyBindings.hpp>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <format>
#include <functional>
#include <map>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <tuple>
#include <utility>

#include <commands/CommandWord.hpp>
#include <commands/Jobs.hpp>
#include <commands/NativeTerminal.hpp>
#include <commands/Pipeline.hpp>
#include <commands/PromptCommands.hpp>
#include <commands/Reader.hpp>
#include <commands/SystemText.hpp>
#include <frontend/Diagnostic.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/prompt/Prompt.hpp>
#include <frontend/prompt/PromptScope.hpp>
#include <program/System.hpp>

namespace endo::interactive
{

namespace
{
    /// How long a function of the user may take to complete a word.
    constexpr auto CompletionLimit = std::chrono::seconds { 2 };

    LineColors colorsOf(TTY const& tty, core::Environment const& variables)
    {
        auto const isWithout = !variables.get("NO_COLOR").value_or("").empty();
        if (!tty.isStderrTerminal() || isWithout)
            return {};
        return &highlightColors;
    }
} // namespace

/// Shows messages on the terminal, or keeps them while the prompt is there.
class SessionMessages final: public engine::PromptMessages
{
  public:
    /// @param host See engine::TerminalMessages, as for the other parameter.
    SessionMessages(runtime::Host& host, LineColors const& colors):
        _shown { host, colors }, _kept { _keeper, colors }
    {
    }

    void show(frontend::Diagnostic const& diagnostic, std::string_view source) override
    {
        (_isKeeping ? _kept : _shown).show(diagnostic, source);
    }

    void show(std::string_view text) override { (_isKeeping ? _kept : _shown).show(text); }

    /// Runs something and shows none of its messages.
    /// @param run What to run.
    /// @return The lines of the messages.
    [[nodiscard]] std::vector<std::string> keepDuring(std::function<void()> const& run)
    {
        _keeper.text.clear();
        _isKeeping = true;
        run();
        _isKeeping = false;
        return _keeper.text | std::views::split('\n')
               | std::views::filter([](auto const& line) { return !line.empty(); })
               | std::ranges::to<std::vector<std::string>>();
    }

  private:
    /// Keeps what is written.
    class Keeper final: public runtime::Host
    {
      public:
        [[nodiscard]] platform::WriteResult write(runtime::Stream /*stream*/,
                                                  std::string_view more) noexcept override
        {
            text += more;
            return platform::WriteResult::Complete;
        }

        [[nodiscard]] platform::WriteResult flush() noexcept override
        {
            return platform::WriteResult::Complete;
        }

        [[nodiscard]] runtime::CtrlC takeInterrupt() noexcept override { return runtime::CtrlC::NotPressed; }

        std::string text; ///< All of it.
    };

    Keeper _keeper;
    engine::TerminalMessages _shown;
    engine::TerminalMessages _kept;
    bool _isKeeping = false;
};

/// Each member refers to some before it.
struct PromptSession::State
{
    /// What the programs of a session with @p parts get.
    [[nodiscard]] static program::System::Surroundings surroundings(Parts const& parts,
                                                                    SixelCapabilityProvider& sixel)
    {
        auto result = engine::surroundingsOf(
            parts.tty, sixel, parts.variables, parts.workingDirectory, parts.arguments);
        if (!parts.endoProgram.empty())
            result.endoProgram = parts.endoProgram;
        return result;
    }

    explicit State(Parts const& parts):
        use { parts.use },
        settings { core::tui::ColorScheme::Dark, parts.use == Use::Typed },
        tty { &parts.tty },
        variables { &parts.variables },
        directory { &parts.workingDirectory },
        integration { &parts.integration },
        sixel { parts.tty, parts.variables },
        system { surroundings(parts, sixel) },
        services { system.services() },
        host { services.standard },
        jobTerminal { use == Use::Typed ? commands::nativeJobTerminal(services.standard) : nullptr },
        jobs { services.processes, jobTerminal.get() },
        requests { services.files, services.workingDirectory },
        trust { services.files, parts.trustFolder },
        display { parts.tty,
                  services.highlighters,
                  [this] {
                      auto const& now = settings.settings();
                      return ListingSettings { .icons = now.lsIcons,
                                               .directorySlash = now.lsDirectorySlash,
                                               .hyperlinks = now.hyperlinks };
                  } },
        messages { host, colorsOf(parts.tty, services.environment) },
        frontEnd { frontend::Catalogue::builtIn(), services.files, parts.moduleFolders },
        trees { engine::treesOf(frontEnd) },
        history { services.files, parts.variables },
        shellCommands { {
            .history = history,
            .bindings = bindings,
            .integration = parts.integration,
            .sources = requests,
            .files = services.files,
            .workingDirectory = parts.workingDirectory,
            .environment = parts.variables,
            .highlighters = services.highlighters,
            .language = core::tui::detectLanguageFromPath("line.endo", &services.highlighters),
            .display = &display,
            .directoryConfig =
                [this](std::span<commands::CommandWord const> arguments) {
                    return sessionFiles->runDirconfig(arguments);
                },
        } },
        reader { frontEnd,
                 frontend::Catalogue::builtIn(),
                 services.files,
                 parts.moduleFolders,
                 parts.workingDirectory },
        words { parts.variables,
                parts.workingDirectory,
                history,
                services.files,
                [this](std::string const& command,
                       std::vector<std::string> const& arguments,
                       std::string const& prefix) { return complete(command, arguments, prefix); } },
        language { reader, frontend::Catalogue::builtIn(), words }
    {
        services.noteInterrupt = &engine::notePress;
        services.jobs = &jobs;
        services.promptCommands = &shellCommands;
        // What a file runs has to be there; a typed word can be a slip.
        services.explainMissing = [this](std::string_view name) {
            auto const meant = lines && lines->isRunningTyped() ? words.closestCommand(name) : std::string {};
            return meant.empty() ? std::string {} : std::format(", did you mean '{}'?", meant);
        };
        services.explainMissingFolder = [this](std::string_view missing) {
            auto const meant =
                lines && lines->isRunningTyped() ? words.closestFolder(missing) : std::string {};
            return meant.empty() ? std::string {} : std::format(", did you mean '{}'?", meant);
        };
        // Now, since the file is written as a whole after a line: what is not known here would be lost.
        if (use == Use::Typed)
            history.load();
    }

    /// Runs something from which no exception may come out. It shows why there was one.
    /// @param fallback The result then.
    /// @param run What to run.
    template <typename Result, typename Run>
    Result guarded(Result fallback, Run const& run)
    {
        try
        {
            return run();
        }
        catch (std::exception const& error)
        {
            auto const text = std::format("endo: {}\n", frontend::printable(error.what()));
            std::ignore = host.write(runtime::Stream::Error, text);
            return fallback;
        }
    }

    /// Asks the function that is registered for a command. The prompt has the terminal.
    engine::RegisteredAnswer complete(std::string const& command,
                                      std::vector<std::string> const& arguments,
                                      std::string const& prefix)
    {
        auto const key = InterruptKey {};
        engine->forgetInterrupt();
        auto answer = engine::RegisteredAnswer {
            .suggestions = {},
            .errors = messages.keepDuring([&] {
                std::ignore = guarded(0, [&] {
                    sessionFiles->needCompleters(*lines, command);
                    return 0;
                });
            }),
        };
        auto found = engine->complete(command, arguments, prefix, CompletionLimit);
        if (found)
            answer.suggestions = *std::move(found);
        else
            answer.errors.push_back(std::move(found.error().message));
        return answer;
    }

    /// Runs the functions that the user has set for the prompt.
    /// @return What they gave, by the names of the properties.
    std::map<std::string, std::string, std::less<>> textsOfFunctions()
    {
        auto texts = std::map<std::string, std::string, std::less<>> {};
        functions->startPrompt();
        for (auto const& property: engine::describeProperties())
            if (property.use == engine::PropertyUse::Function)
                if (auto text = functions->value(std::string { property.name }))
                    texts.emplace(property.name, *std::move(text));
        return texts;
    }

    /// Warns of the jobs that are stopped, such as an editor with a text that is not saved.
    /// @param hasWarned Whether the user has just been warned, so that they mean it.
    /// @return Whether the shell can end.
    Leaving askToLeave(bool hasWarned)
    {
        if (hasWarned || use != Use::Typed || engine::hasHungUp())
            return Leaving::Allowed;
        auto text = std::string {};
        for (auto const& job: jobs.list())
            if (job.state == commands::JobState::Stopped)
                text += commands::describeJob(job) + '\n';
        if (text.empty())
            return Leaving::Allowed;
        messages.show("there are stopped jobs:\n" + text
                      + "'fg' goes on with one. To leave and end them, repeat 'exit' or Ctrl-D.");
        std::ignore = host.flush();
        hasWarnedOfJobs = true;
        return Leaving::Refused;
    }

    /// Runs a line and sets shellExit.
    /// @return `$?`.
    int run(std::string const& line)
    {
        std::ignore = jobs.takeSignaledEnd();
        // If the line does something else, the warning is long ago.
        auto const hasWarned = std::exchange(hasWarnedOfJobs, false);
        auto const result = lines->runLine(line);
        auto const isIncomplete = result.status == frontend::InputStatus::Incomplete;
        fitness = isIncomplete || result.status == frontend::InputStatus::Faulty ? LineFitness::Refused
                                                                                 : LineFitness::Fit;
        if (isIncomplete)
            lines->refuseIncomplete(line);
        std::ignore = host.flush();
        shellExit = result.shellExit;
        // A program can also end with this code by itself; then the line has failed, but was not stopped.
        ending = result.end == frontend::PartEnd::Stopped && !shellExit
                         && result.exitCode == commands::StoppedExitCode
                     ? LineEnding::ByKey
                     : LineEnding::Own;
        if (shellExit && askToLeave(hasWarned) == Leaving::Refused)
        {
            shellExit.reset();
            engine->setLastExitCode(EXIT_FAILURE);
            return EXIT_FAILURE;
        }
        if (isIncomplete)
            return EXIT_FAILURE;
        return result.status == frontend::InputStatus::Empty ? lastExitCode : result.exitCode;
    }

    /// Sets `$?` where no line has run.
    void setExitCode(int code)
    {
        lastExitCode = code;
        engine->setLastExitCode(code);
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
        if (answer && answer->ends_with('\n'))
        {
            answer->pop_back();
            return *std::move(answer);
        }
        // Ctrl-C and Ctrl-D leave the cursor behind the question.
        std::ignore = host.write(runtime::Stream::Output, "\n");
        return std::string {};
    }

    Use use;
    /// Dark until the terminal says something else, see setColorScheme().
    engine::SettingsOfShell settings;
    TTY const* tty;                                    ///< Never null.
    core::platform::ProcessEnvironment* variables;     ///< Never null.
    core::platform::WorkingDirectory const* directory; ///< Never null.
    ShellIntegration* integration;                     ///< Never null.
    core::tui::KeyBindings bindings = core::tui::KeyBindings::defaults();
    TerminalSixelCapability sixel;
    program::System system;
    commands::Services services;
    engine::ProcessHost host;
    std::unique_ptr<commands::JobTerminal> jobTerminal; ///< Null if jobs cannot be stopped here.
    commands::Jobs jobs;
    engine::SourceRequests requests;
    engine::TrustFolder trust;
    engine::TerminalDisplay display;
    SessionMessages messages;
    frontend::PromptFrontEnd frontEnd;
    std::unique_ptr<engine::PromptTrees> trees;
    PersistentHistory history;
    engine::PromptCommandsOfShell shellCommands;
    engine::PromptLineReader reader;
    engine::ShellCommandWords words;
    engine::StrictLineLanguage language;
    std::optional<engine::Engine> engine;               ///< Set by create().
    std::optional<engine::PropertyFunctions> functions; ///< Set by create().
    std::optional<engine::SessionFiles> sessionFiles;   ///< Set by create().
    std::optional<engine::PromptLines> lines;           ///< Set by create().
    int lastExitCode = 0;
    std::optional<int> shellExit;           ///< See LineResult::shellExit.
    bool hasWarnedOfJobs = false;           ///< Whether askToLeave() has refused, and no line has run since.
    LineFitness fitness = LineFitness::Fit; ///< Of the last line.
    LineEnding ending = LineEnding::Own;    ///< Of the last line.
    std::string folder;                     ///< The working directory when it was last known.
};

std::expected<std::unique_ptr<PromptSession>, std::string> PromptSession::create(Parts const& parts)
{
    auto state = std::make_unique<State>(parts);
    auto engine = engine::Engine::create({ .host = state->host,
                                           .library = state->system.library(),
                                           .services = state->services,
                                           .properties = &state->settings,
                                           .bindings = &state->bindings,
                                           .display = &state->display,
                                           .memory = parts.memory });
    if (!engine)
        return std::unexpected { std::move(engine.error()) };
    state->engine.emplace(*std::move(engine));
    state->functions.emplace(*state->engine, state->messages);
    auto places = parts.places;
    places.moduleFolders = parts.moduleFolders;
    state->sessionFiles.emplace(
        engine::SessionFiles::Parts {
            .engine = *state->engine,
            .trees = *state->trees,
            .trust = state->trust,
            .files = state->services.files,
            .directory = parts.workingDirectory,
            .variables = *state->variables,
            .requests = state->requests,
            .messages = state->messages,
            .isTaken =
                [self = state.get()](std::string_view name) {
                    return engine::isCommand(name, *self->variables, self->services.files);
                },
            .isDefined =
                [self = state.get()](std::string_view name, std::optional<frontend::Layer> besides) {
                    return self->frontEnd.scope().isDefined(name, besides);
                },
            .ask = [self = state.get()](std::string_view text) { return self->ask(text); },
            .tellSlowStart =
                [self = state.get()] {
                    // An editor or multiplexer that it has started owns the screen.
                    if (self->jobTerminal == nullptr || self->jobTerminal->readsLines())
                        self->tty->writeToStderr("endo: init.endo is still running; Ctrl-C ends it\n");
                },
        },
        std::move(places));
    state->lines.emplace(*state->engine,
                         *state->trees,
                         parts.workingDirectory,
                         state->messages,
                         state->requests,
                         parts.use == Use::Typed ? &*state->sessionFiles : nullptr);
    return std::unique_ptr<PromptSession> { new PromptSession { std::move(state) } };
}

PromptSession::PromptSession(std::unique_ptr<State> state) noexcept: _state { std::move(state) }
{
}

PromptSession::~PromptSession() = default;

LineLanguage& PromptSession::language() noexcept
{
    return _state->language;
}

History const& PromptSession::history() const noexcept
{
    return _state->history;
}

std::optional<int> PromptSession::start()
{
    return _state->guarded(std::optional<int> {}, [this] {
        _state->history.autoImportIfEmpty();
        auto const exitCode = _state->sessionFiles->start(*_state->lines);
        std::ignore = _state->host.flush();
        return exitCode;
    });
}

PromptLook PromptSession::look()
{
    return _state->guarded(PromptLook {}, [this] {
        if (auto const size = _state->tty->getSize())
        {
            setTerminalSize(*_state->variables, *size);
            auto& terminal = _state->services.terminal;
            terminal.columns = size->cols;
            terminal.rows = size->rows;
            terminal.widthInPixels = size->xpixel;
            terminal.heightInPixels = size->ypixel;
        }
        auto const& settings = _state->settings.settings();
        _state->services.terminal.hyperlinks = settings.hyperlinks;
        _state->engine->setTerminal(_state->services.terminal);
        // One that somebody has deleted is still what the user knows.
        if (auto const folder = commands::currentDirectory(*_state->directory))
            _state->folder = core::platform::normalizePath(*folder);
        auto look = PromptLook { .directory = _state->folder,
                                 .lastExitCode = _state->lastExitCode,
                                 .texts = _state->textsOfFunctions(),
                                 .bindings = _state->bindings,
                                 .hyperlinks = settings.hyperlinks };
        if (_state->settings.takeChange())
        {
            look.config = settings.prompt;
            _state->integration->setEnabled(settings.integration);
        }
        return look;
    });
}

std::vector<std::string> PromptSession::takeNews()
{
    return _state->guarded(std::vector<std::string> {}, [this] {
        auto news = std::vector<std::string> {};
        for (auto const& job: _state->jobs.takeNews())
            news.push_back(frontend::printable(commands::describeJob(job)));
        return news;
    });
}

void PromptSession::expectLine()
{
    _state->lines->expectLine();
}

void PromptSession::interruptLine()
{
    _state->setExitCode(commands::StoppedExitCode);
}

Leaving PromptSession::askToLeave()
{
    return _state->guarded(Leaving::Allowed, [this] {
        return _state->askToLeave(std::exchange(_state->hasWarnedOfJobs, false));
    });
}

LineResult PromptSession::run(std::string const& line)
{
    auto const isKept = _state->guarded(false, [&] {
        return _state->use == Use::Typed
               && engine::keepLine(_state->history, line, *_state->directory, *_state->variables);
    });
    _state->lastExitCode = _state->guarded(EXIT_FAILURE, [&] { return _state->run(line); });
    if (isKept)
        _state->history.markLastResult(_state->lastExitCode);
    auto outcome =
        shellintegration::CommandOutcome { .status = _state->lastExitCode, .signal = std::nullopt };
    // Only if the line has ended with it: something else can have run behind that program.
    if (auto const end = _state->jobs.takeSignaledEnd(); end && end->code == outcome.status)
    {
        outcome.signal = end->signal;
        outcome.stopped = end->isStopped;
    }
    return { .outcome = outcome,
             .shellExit = _state->shellExit,
             .memory = isKept ? LineMemory::Kept : LineMemory::Forgotten,
             .fitness = _state->fitness,
             .ending = outcome.stopped ? LineEnding::ByKey : _state->ending };
}

PromptConfig PromptSession::setColorScheme(core::tui::ColorScheme scheme)
{
    _state->settings.setColorScheme(scheme);
    return _state->settings.settings().prompt;
}

TerminalState PromptSession::terminal() const
{
    return engine::hasHungUp() ? TerminalState::Gone : TerminalState::Present;
}

void PromptSession::end(TerminalState terminal)
{
    // Also if only the terminal's input has ended so far.
    if (terminal == TerminalState::Gone && engine::heedsHangUp())
    {
        _state->jobs.hangUp();
        // A program that did not want to end has used it up.
        engine::renewClosingPatience();
    }
    std::ignore = _state->guarded(0, [this] {
        _state->lines->leaveAll();
        return 0;
    });
    std::ignore = _state->host.flush();
}

} // namespace endo::interactive
