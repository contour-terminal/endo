// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <shell/interactive/AgentMode.hpp>
#include <shell/interactive/InputLine.hpp>
#include <shell/interactive/ShellSession.hpp>

#include <core/Clock.hpp>

#include <optional>
#include <string>

/// @file InteractiveShell.hpp
/// The shell that a user talks to.

namespace endo
{
class ShellIntegration;
class TTY;
} // namespace endo

namespace endo::interactive
{

/// How a shell has ended.
struct ShellEnd
{
    int exitCode = 0;          ///< Its exit code; 0 if the terminal went away.
    TerminalState terminal {}; ///< Whether that is why.
    bool operator==(ShellEnd const&) const = default;
};

/// Shows a prompt, runs what is entered, and so on until the user leaves. It only knows the order of things.
class InteractiveShell
{
  public:
    /// What it works with; all of it must outlive this object.
    struct Parts
    {
        InputLine& input;              ///< Gets the lines.
        ShellSession& session;         ///< Runs them.
        ShellIntegration& integration; ///< Tells the terminal where prompts and output are.
        TTY& tty;                      ///< Gets the title.
        core::IClock const& clock;     ///< Measures how long a line takes.
        AgentMode* agent = nullptr;    ///< Runs for AgentRequested; null if there is none.
    };

    /// @param parts What it works with.
    explicit InteractiveShell(Parts const& parts) noexcept: _parts { parts } {}

    /// Runs until the user leaves or the terminal goes away.
    /// @return Which of both, and the exit code.
    [[nodiscard]] ShellEnd run();

  private:
    /// Runs one line.
    /// @param line The line.
    /// @param look What the prompt in front of it has shown.
    /// @return The exit code if the shell has to end.
    std::optional<int> runLine(std::string const& line, PromptLook const& look);

    /// Ends the session.
    /// @return As run().
    ShellEnd finish(int code, TerminalState terminal);

    void setTitle(std::string title) const;

    Parts _parts;
    std::chrono::milliseconds _lastDuration { 0 };
};

} // namespace endo::interactive
