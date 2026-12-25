// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <shell/ui/PromptConfig.hpp>

#include <core/tui/KeyBindings.hpp>
#include <core/tui/Terminal.hpp>

#include <chrono>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <variant>
#include <vector>

/// @file InputLine.hpp
/// Where the lines of the prompt come from.

namespace endo::interactive
{

/// What the prompt shows beside what it finds out itself. Everything is ready: to draw it runs no program.
struct PromptLook
{
    std::string directory;                        ///< The working directory, as the user knows it.
    int lastExitCode = 0;                         ///< `$?`.
    std::chrono::milliseconds lastDuration { 0 }; ///< How long the last line took.
    /// What the functions of the prompt gave, by the names of their properties, such as `Prompt.indicator`.
    std::map<std::string, std::string, std::less<>> texts;
    std::optional<PromptConfig> config = std::nullopt; ///< How the prompt looks, if that has changed.
    core::tui::KeyBindings bindings;                   ///< What the keys do.
    bool hyperlinks = true;                            ///< Whether paths can be clicked.
};

/// The user has entered a line.
struct EnteredLine
{
    std::string text; ///< The line; can have several lines of text.
    bool operator==(EnteredLine const&) const = default;
};

/// The user has given up a line with Ctrl-C, which counts as the end of a command. A new prompt follows.
struct InterruptedLine
{
    bool operator==(InterruptedLine const&) const = default;
};

/// There is no line, but nothing has happened either, such as after the key for a new prompt.
struct AbandonedLine
{
    bool operator==(AbandonedLine const&) const = default;
};

/// The user wants to leave the shell: Ctrl-D.
struct EndOfInput
{
    bool operator==(EndOfInput const&) const = default;
};

/// The user wants to talk to the agent: `#` in an empty line. Only if there is one.
struct AgentRequested
{
    bool operator==(AgentRequested const&) const = default;
};

/// The terminal does not exist any more.
struct TerminalIsGone
{
    bool operator==(TerminalIsGone const&) const = default;
};

/// What InputLine::read() ends with.
using Input =
    std::variant<EnteredLine, InterruptedLine, AbandonedLine, AgentRequested, EndOfInput, TerminalIsGone>;

/// What an InputLine tells and asks while it reads.
class InputListener
{
  public:
    InputListener() = default;
    InputListener(InputListener const&) = delete;
    InputListener(InputListener&&) = delete;
    InputListener& operator=(InputListener const&) = delete;
    InputListener& operator=(InputListener&&) = delete;
    virtual ~InputListener() = default;

    /// Called if the terminal has become dark or light.
    /// @param scheme What it is now.
    /// @return How the prompt looks from now on.
    [[nodiscard]] virtual PromptConfig colorSchemeChanged(core::tui::ColorScheme scheme) = 0;

    /// Asked now and then while the user types.
    /// @return Lines to show above the prompt, without their ends.
    [[nodiscard]] virtual std::vector<std::string> takeNews() = 0;
};

/// Lets the user type a line. The terminal has two modes: that of the prompt, in which keys are only read,
/// and the normal one, in which programs run. At first it is in its normal mode.
class InputLine
{
  public:
    InputLine() = default;
    InputLine(InputLine const&) = delete;
    InputLine(InputLine&&) = delete;
    InputLine& operator=(InputLine const&) = delete;
    InputLine& operator=(InputLine&&) = delete;
    virtual ~InputLine() = default;

    /// Puts the terminal into the mode of the prompt. If the last output has no line end, this shows a mark
    /// and starts a new line.
    virtual void takeTerminal() = 0;

    /// Drops the keys that have arrived already, and says so. After takeTerminal(). Behind a line that was
    /// refused they can be the rest of it: the text of a here-document must not run as commands. A key that
    /// arrives later was typed after the message.
    virtual void dropTypedAhead() = 0;

    /// Forgets the keys that have been read already, before takeTerminal(). When Ctrl-C ends a program, the
    /// terminal does so with those that nobody has read, and to the user they are all the same: other shells
    /// run nothing of what was typed before it. What is typed behind the key stays.
    virtual void forgetReadKeys() = 0;

    /// Puts the terminal into its normal mode, for programs. Keys that have arrived stay for the next read().
    virtual void giveTerminal() = 0;

    /// Runs something in the mode of the prompt, but with Ctrl-C as a signal. Nothing that was typed is lost.
    /// @param run What to run.
    virtual void withInterrupt(std::function<void()> const& run) = 0;

    /// Shows lines in the mode of the prompt, while no prompt is drawn.
    /// @param lines The lines, without their ends.
    virtual void print(std::vector<std::string> const& lines) = 0;

    /// Draws a new prompt.
    /// @param look What it shows.
    virtual void draw(PromptLook const& look) = 0;

    /// Waits for a line in the prompt that draw() has drawn.
    /// @param listener Is told and asked meanwhile.
    /// @return The line, or why there is none.
    [[nodiscard]] virtual Input read(InputListener& listener) = 0;

    /// Lets the user get a line back, with the arrow keys.
    /// @param line The line.
    virtual void remember(std::string const& line) = 0;
};

} // namespace endo::interactive
