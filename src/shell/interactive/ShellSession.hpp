// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <shell/ContextSignalling.hpp>
#include <shell/interactive/InputLine.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

/// @file ShellSession.hpp
/// What runs the lines of the prompt.

namespace endo::interactive
{

/// Whether a line is kept in the history.
enum class LineMemory : uint8_t
{
    Forgotten, ///< It is not, such as one that begins with a blank.
    Kept,
};

/// Whether a line was fit to run.
enum class LineFitness : uint8_t
{
    Fit,
    Refused, ///< It has a mistake or is incomplete, so nothing of it ran.
};

/// Whether a key has ended a line before its time.
enum class LineEnding : uint8_t
{
    Own,
    ByKey, ///< Ctrl-C has ended it, or Ctrl-Z has stopped its program.
};

/// What became of a line.
struct LineResult
{
    shellintegration::CommandOutcome outcome;    ///< `$?`, and how the last program ended.
    std::optional<int> shellExit = std::nullopt; ///< Set if the shell has to end, with this exit code.
    LineMemory memory = LineMemory::Forgotten;   ///< Whether the user can get it back.
    LineFitness fitness = LineFitness::Fit;      ///< Whether it ran at all.
    LineEnding ending = LineEnding::Own;         ///< Whether it came to its own end.
};

/// Whether the user can leave the shell now.
enum class Leaving : uint8_t
{
    Refused, ///< Not yet. The session has said why, and how to leave all the same.
    Allowed,
};

/// Whether there is still somebody to talk to.
enum class TerminalState : uint8_t
{
    Present,
    Gone,
};

/// Runs what the user enters, and has all that lives from one line to the next. Knows nothing of drawing and
/// keys. Whatever goes wrong in a function here is shown by it, and does not leave it as an exception.
class ShellSession
{
  public:
    ShellSession() = default;
    ShellSession(ShellSession const&) = delete;
    ShellSession(ShellSession&&) = delete;
    ShellSession& operator=(ShellSession const&) = delete;
    ShellSession& operator=(ShellSession&&) = delete;
    virtual ~ShellSession() = default;

    /// Runs the files that belong to the start, with the terminal in its normal mode.
    /// @return The exit code if one of them ends the shell.
    [[nodiscard]] virtual std::optional<int> start() = 0;

    /// Runs the functions of the prompt. To be called where Ctrl-C is a signal, so that it ends them.
    /// @return What the next prompt shows, without lastDuration.
    [[nodiscard]] virtual PromptLook look() = 0;

    /// @return What there is to tell of jobs in the background, as lines without their ends. Each is told
    ///         once.
    [[nodiscard]] virtual std::vector<std::string> takeNews() = 0;

    /// Called when the user has entered a line, before anything is done with it: Ctrl-C from before counts no
    /// more, and from now on it ends the line. run() follows.
    virtual void expectLine() = 0;

    /// Called when the user has given up a line with Ctrl-C. Nothing keeps it, but `$?` says so.
    virtual void interruptLine() = 0;

    /// Called when the user wants to leave with Ctrl-D, with the terminal in its normal mode. For `exit`,
    /// run() decides the same: it is refused once if a job is stopped, since that would be lost.
    [[nodiscard]] virtual Leaving askToLeave() = 0;

    /// Keeps a line in the history and runs it.
    /// @param line The line.
    /// @return What became of it.
    [[nodiscard]] virtual LineResult run(std::string const& line) = 0;

    /// @param scheme Whether the terminal is dark or light now.
    /// @return How the prompt looks from now on.
    virtual PromptConfig setColorScheme(core::tui::ColorScheme scheme) = 0;

    /// @return Whether the terminal went away while something ran here. Then nothing else should run.
    [[nodiscard]] virtual TerminalState terminal() const = 0;

    /// Closes all that is open, with the terminal in its normal mode. The last call.
    /// @param terminal Whether there is still a terminal. If not, the jobs are told.
    virtual void end(TerminalState terminal) = 0;
};

} // namespace endo::interactive
