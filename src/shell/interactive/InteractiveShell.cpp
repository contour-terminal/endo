// SPDX-License-Identifier: Apache-2.0
#include <shell/ShellIntegration.hpp>
#include <shell/TTY.hpp>
#include <shell/interactive/InteractiveShell.hpp>

#include <algorithm>
#include <cstdlib>
#include <utility>
#include <variant>

#include <frontend/Diagnostic.hpp>

namespace endo::interactive
{

namespace
{
    /// Tells the terminal about a prompt, and the prompt about jobs.
    class Listener final: public InputListener
    {
      public:
        Listener(ShellIntegration& integration, ShellSession& session, std::string const& directory):
            _integration { &integration }, _session { &session }, _directory { &directory }
        {
        }

        void promptIsDrawn() override { _integration->afterPromptDrawn(*_directory); }

        [[nodiscard]] std::vector<std::string> takeNews() override { return _session->takeNews(); }

      private:
        ShellIntegration* _integration; ///< Never null.
        ShellSession* _session;         ///< Never null.
        std::string const* _directory;  ///< Never null.
    };
} // namespace

int InteractiveShell::run()
{
    auto& [input, session, integration, tty, clock] = _parts;
    if (auto const code = session.start())
        return finish(*code, session.terminal());

    while (session.terminal() == TerminalState::Present)
    {
        showNews();
        auto look = session.look();
        look.lastDuration = _lastDuration;
        if (session.terminal() == TerminalState::Gone)
            break;

        setTitle(look.directory);
        integration.beforePrompt(look.directory);
        auto listener = Listener { integration, session, look.directory };
        auto const entered = input.read(look, listener);

        if (std::holds_alternative<TerminalIsGone>(entered))
            break;
        if (std::holds_alternative<EndOfInput>(entered))
            return finish(EXIT_SUCCESS, TerminalState::Present);
        if (auto const* const line = std::get_if<EnteredLine>(&entered))
            if (auto const code = runLine(line->text, look))
                return finish(*code, session.terminal());
    }
    return finish(EXIT_SUCCESS, TerminalState::Gone);
}

std::optional<int> InteractiveShell::runLine(std::string const& line, PromptLook const& look)
{
    setTitle(line);
    _parts.integration.commandStarted(line, look.directory);
    auto const start = _parts.clock.now();
    auto const result = _parts.session.run(line);
    _lastDuration = std::chrono::duration_cast<std::chrono::milliseconds>(_parts.clock.now() - start);
    if (_parts.session.terminal() == TerminalState::Present)
        _parts.integration.commandFinished(result.outcome);
    if (result.memory == LineMemory::Kept)
        _parts.input.remember(line);
    return result.shellExit;
}

int InteractiveShell::finish(int code, TerminalState terminal)
{
    _parts.session.end(terminal);
    if (terminal == TerminalState::Gone)
        return EXIT_SUCCESS;
    _parts.integration.sessionEnded(code);
    return code;
}

void InteractiveShell::showNews()
{
    for (auto const& news: _parts.session.takeNews())
        _parts.tty.writeToStdout(news + '\n');
}

void InteractiveShell::setTitle(std::string title) const
{
    if (!_parts.tty.isTerminal())
        return;
    std::ranges::replace_if(title, [](char each) { return each == '\n' || each == '\t'; }, ' ');
    _parts.tty.writeToStdout("\033]2;" + frontend::printable(title) + "\033\\");
}

} // namespace endo::interactive
