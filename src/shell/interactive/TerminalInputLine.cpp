// SPDX-License-Identifier: Apache-2.0
#include <shell/ShellIntegration.hpp>
#include <shell/engine/ProcessHost.hpp>
#include <shell/interactive/InterruptKey.hpp>
#include <shell/interactive/ShellVariables.hpp>
#include <shell/interactive/TerminalInputLine.hpp>

#include <core/platform/PathUtils.hpp>
#include <core/platform/SystemInfo.hpp>
#include <core/platform/UserPaths.hpp>
#include <core/tui/InputEvent.hpp>
#include <core/tui/Theme.hpp>

#include <chrono>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>

namespace endo::interactive
{

using core::platform::SignalHandler;

TerminalInputLine::Signals::Signals(core::platform::SignalCallback& callback)
{
    // The same is asked for as nativeHandle() later.
    std::ignore = SignalHandler::initialize(&callback);
}

TerminalInputLine::Signals::~Signals()
{
    SignalHandler::restore();
}

TerminalInputLine::TerminalInputLine(Parts const& parts):
    _parts { parts }, _signals { *this }, _prompt { parts.language }
{
    _prompt.setHistory(&_parts.history);
    _prompt.setEnvironmentProvider(&_parts.environment);
    _prompt.setWorkingDirectory(&_parts.workingDirectory);
    _prompt.setFileSystem(&_parts.files);
    _prompt.setAgentKey(_parts.agentKey);
    _prompt.setZoneSequences(
        [this](shellintegration::PromptZone zone) { return _parts.integration.promptZoneSequence(zone); });
    // The functions have run when the prompt is drawn.
    _prompt.setDynamicFieldResolver([this](std::string const& name) -> std::optional<std::string> {
        auto const found = _look.texts.find(name);
        return found != _look.texts.end() ? std::optional { found->second } : std::nullopt;
    });
    _prompt.setOnIdle([] { SignalHandler::processPendingSignals(); });
    // Nothing wakes the prompt for SIGHUP, nor at the right moment for the end of a job: SIGCHLD comes before
    // commands::Jobs has noted it, and not at all on macOS and Windows.
    _prompt.setLongestWait(std::chrono::seconds { 1 });
    _prompt.setHangUpQuestion(&engine::hasHungUp);
    _prompt.setNewsSource(
        [this] { return _listener != nullptr ? _listener->takeNews() : std::vector<std::string> {}; });
    _prompt.terminal().onColorSchemeChanged(
        [this](core::tui::ColorScheme scheme) { setColorScheme(scheme); });

    // The terminal says here already whether it is dark or light.
    _prompt.ensureInitialized();
    _backend = core::net::makeDefaultBackend();
    _loop.emplace(*_backend);
    _runtime.emplace(*_loop,
                     _prompt.terminal(),
                     core::tui::runtime::TuiRuntimeOptions { .signalFd = SignalHandler::nativeHandle() });
    // Ctrl-C is a key while the prompt reads. A signal from somewhere else must not end the loop.
    _runtime->setInterruptHandler([] {});
    _prompt.suspend();
}

TerminalInputLine::~TerminalInputLine() = default;

void TerminalInputLine::takeTerminal()
{
    // Those from before are not meant for the prompt, see onSigtstp().
    SignalHandler::processSignalFd();
    SignalHandler::processPendingSignals();
    _prompt.continueAfterEof();
    _prompt.resume();
    _hasTerminal = true;
}

void TerminalInputLine::dropTypedAhead()
{
    auto& input = _prompt.terminal().input();
    auto hasDropped = false;
    auto const drop = [&](core::tui::InputEvent const& event) {
        auto const* const key = std::get_if<core::tui::KeyEvent>(&event);
        // Nobody misses an Enter alone.
        if (key != nullptr ? key->key != core::tui::KeyCode::Enter && key->key != core::tui::KeyCode::KpEnter
                           : std::holds_alternative<core::tui::PasteEvent>(event))
            hasDropped = true;
    };
    while (true)
    {
        while (_runtime->hasBufferedInput())
            drop(_runtime->popBufferedInput());
        if (input.inputClosed() || !input.hasWaitingInput())
            break;
        input.unread(input.readReadyInput());
    }
    if (hasDropped)
        print({ "endo: the line above was refused, so what was typed behind it does not run" });
}

void TerminalInputLine::forgetReadKeys()
{
    while (_runtime->hasBufferedInput())
        std::ignore = _runtime->popBufferedInput();
}

void TerminalInputLine::giveTerminal()
{
    _prompt.suspend();
    _hasTerminal = false;
}

void TerminalInputLine::withInterrupt(std::function<void()> const& run)
{
    auto const key = InterruptKey {};
    run();
}

void TerminalInputLine::print(std::vector<std::string> const& lines)
{
    if (lines.empty())
        return;
    auto& output = _prompt.terminal().output();
    for (auto const& line: lines)
    {
        output.writeRaw(line);
        output.carriageReturn();
        output.linefeed();
    }
    output.flush();
}

void TerminalInputLine::draw(PromptLook const& look)
{
    SignalHandler::processPendingSignals();
    _look = look;
    if (look.config)
        _prompt.setPromptConfig(*look.config);
    _prompt.setKeyBindings(look.bindings);
    auto context = PromptContext {};
    // The case of the path as it is on the disk, also for the home, since the two are compared.
    context.cwd = core::platform::canonicalCasePath(look.directory);
    if (auto const home = core::platform::homeDirectory(_parts.environment))
        context.homePath = core::platform::canonicalCasePath(*home);
    context.lastExitCode = look.lastExitCode;
    context.lastDuration = look.lastDuration;
    context.terminalWidth = _prompt.terminal().columns();
    context.isSSH = _parts.environment.get("SSH_CONNECTION").has_value();
    context.hostname = core::platform::cachedHostName();
    context.username = core::platform::userName(_parts.environment).value_or("");
    context.shellLevel = shellLevelOf(_parts.environment);
    context.hyperlinks = look.hyperlinks;
    context.theme = &core::tui::currentTheme();
    context.cellPixelWidth = _prompt.terminal().cellPixelWidth();
    context.cellPixelHeight = _prompt.terminal().cellPixelHeight();
    _prompt.setPromptContext(std::move(context));
    // The last line can have defined names.
    _prompt.languageChanged();
    _prompt.display();
}

Input TerminalInputLine::read(InputListener& listener)
{
    _listener = &listener;
    auto text = _runtime->blockOn(_prompt.read(&*_runtime));
    _listener = nullptr;
    if (_prompt.terminalGone())
        return TerminalIsGone {};
    if (!isReady())
        return EndOfInput {};
    if (_prompt.lastAction() == PromptComponent::Action::Submit)
        return EnteredLine { std::move(text) };
    if (_prompt.lastAction() == PromptComponent::Action::Abort)
        return InterruptedLine {};
    if (_prompt.lastAction() == PromptComponent::Action::AgentMode)
        return AgentRequested {};
    return AbandonedLine {};
}

void TerminalInputLine::remember(std::string const& line)
{
    _prompt.addHistory(line);
}

void TerminalInputLine::onSigtstp()
{
    if (!_hasTerminal)
        return;
    giveTerminal();
    SignalHandler::suspendSelf();
    takeTerminal();
    _prompt.display();
}

void TerminalInputLine::setColorScheme(core::tui::ColorScheme scheme)
{
    auto& themes = core::tui::ThemeManager::instance();
    themes.setCurrent(scheme == core::tui::ColorScheme::Light ? core::tui::lightTheme()
                                                              : core::tui::darkTheme());
    _prompt.setTheme(themes.current());
    if (_listener != nullptr)
        _prompt.setPromptConfig(_listener->colorSchemeChanged(scheme));
}

} // namespace endo::interactive
