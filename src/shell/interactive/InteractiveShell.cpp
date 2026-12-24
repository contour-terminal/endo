// SPDX-License-Identifier: Apache-2.0
#include <shell/ShellIntegration.hpp>
#include <shell/TTY.hpp>
#include <shell/interactive/InteractiveShell.hpp>

#include <algorithm>
#include <cstdlib>
#include <exception>
#include <tuple>
#include <utility>
#include <variant>

#include <frontend/Diagnostic.hpp>

namespace endo::interactive
{

namespace
{
    /// Passes on what an input line tells and asks.
    class Listener final: public InputListener
    {
      public:
        explicit Listener(ShellSession& session) noexcept: _session { &session } {}

        [[nodiscard]] PromptConfig colorSchemeChanged(core::tui::ColorScheme scheme) override
        {
            return _session->setColorScheme(scheme);
        }

        [[nodiscard]] std::vector<std::string> takeNews() override { return _session->takeNews(); }

      private:
        ShellSession* _session; ///< Never null.
    };

    /// Tells the terminal something. If it is gone, that does not matter here: InputLine::read() reports it.
    /// @param tell Writes to the terminal.
    template <typename Tell>
    void trying(Tell const& tell) noexcept
    {
        try
        {
            tell();
        }
        catch (std::exception const&)
        {
            // There is nobody to show it to.
            std::ignore = nullptr;
        }
    }
} // namespace

ShellEnd InteractiveShell::run()
{
    auto& [input, session, integration, tty, clock, agent] = _parts;
    if (auto const code = session.start())
        return finish(*code, session.terminal());

    auto listener = Listener { session };
    input.takeTerminal();
    while (session.terminal() == TerminalState::Present)
    {
        input.print(session.takeNews());
        auto look = PromptLook {};
        input.withInterrupt([&] { look = session.look(); });
        look.lastDuration = _lastDuration;
        if (session.terminal() == TerminalState::Gone)
            break;

        setTitle(look.directory);
        trying([&] { integration.beforePrompt(look.directory); });
        input.draw(look);
        trying([&] { integration.afterPromptDrawn(look.directory); });
        auto const entered = input.read(listener);

        if (std::holds_alternative<TerminalIsGone>(entered))
            break;
        if (std::holds_alternative<EndOfInput>(entered))
        {
            input.giveTerminal();
            if (session.askToLeave() == Leaving::Allowed)
                return finish(EXIT_SUCCESS, session.terminal());
            input.takeTerminal();
        }
        if (std::holds_alternative<AgentRequested>(entered) && agent != nullptr)
            agent->run();
        if (std::holds_alternative<InterruptedLine>(entered))
        {
            session.interruptLine();
            _lastDuration = {};
        }
        if (auto const* const line = std::get_if<EnteredLine>(&entered))
            if (auto const code = runLine(line->text, look))
                return finish(*code, session.terminal());
    }
    return finish(EXIT_SUCCESS, TerminalState::Gone);
}

std::optional<int> InteractiveShell::runLine(std::string const& line, PromptLook const& look)
{
    // Until the terminal is in its normal mode, Ctrl-C is a key. From then on it is meant for this line.
    _parts.session.expectLine();
    _parts.input.giveTerminal();
    setTitle(line);
    trying([&] { _parts.integration.commandStarted(line, look.directory); });
    auto const start = _parts.clock.now();
    auto const result = _parts.session.run(line);
    _lastDuration = std::chrono::duration_cast<std::chrono::milliseconds>(_parts.clock.now() - start);
    if (_parts.session.terminal() == TerminalState::Present)
        trying([&] { _parts.integration.commandFinished(result.outcome); });
    if (result.memory == LineMemory::Kept)
        _parts.input.remember(line);
    if (_parts.session.terminal() == TerminalState::Present && !result.shellExit)
    {
        if (result.ending == LineEnding::ByKey)
            _parts.input.forgetReadKeys();
        _parts.input.takeTerminal();
        if (result.fitness == LineFitness::Refused)
            _parts.input.dropTypedAhead();
    }
    return result.shellExit;
}

ShellEnd InteractiveShell::finish(int code, TerminalState terminal)
{
    _parts.session.end(terminal);
    if (terminal == TerminalState::Gone)
        return { .exitCode = EXIT_SUCCESS, .terminal = terminal };
    trying([&] { _parts.integration.sessionEnded(code); });
    return { .exitCode = code, .terminal = terminal };
}

void InteractiveShell::setTitle(std::string title) const
{
    if (!_parts.tty.isTerminal())
        return;
    std::ranges::replace_if(title, [](char each) { return each == '\n' || each == '\t'; }, ' ');
    trying([&] { _parts.tty.writeToStdout("\033]2;" + frontend::printable(title) + "\033\\"); });
}

} // namespace endo::interactive
