// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <chrono>
#include <map>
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
    std::map<std::string, std::string, std::less<>> texts = {};
};

/// The user has entered a line.
struct EnteredLine
{
    std::string text; ///< The line; can have several lines of text.
    bool operator==(EnteredLine const&) const = default;
};

/// The user has given up a line, for example with Ctrl-C. A new prompt follows.
struct AbandonedLine
{
    bool operator==(AbandonedLine const&) const = default;
};

/// The user wants to leave the shell: Ctrl-D.
struct EndOfInput
{
    bool operator==(EndOfInput const&) const = default;
};

/// The terminal does not exist any more.
struct TerminalIsGone
{
    bool operator==(TerminalIsGone const&) const = default;
};

/// What InputLine::read() ends with.
using Input = std::variant<EnteredLine, AbandonedLine, EndOfInput, TerminalIsGone>;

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

    /// Called once the prompt stands on the terminal, before the user can type.
    virtual void promptIsDrawn() = 0;

    /// Asked now and then while the user types, at the latest once something has woken the terminal.
    /// @return Lines to show above the prompt, without their ends.
    [[nodiscard]] virtual std::vector<std::string> takeNews() = 0;
};

/// Lets the user type a line. Between two calls of read() the terminal is in its normal mode and belongs to
/// whoever runs then.
class InputLine
{
  public:
    InputLine() = default;
    InputLine(InputLine const&) = delete;
    InputLine(InputLine&&) = delete;
    InputLine& operator=(InputLine const&) = delete;
    InputLine& operator=(InputLine&&) = delete;
    virtual ~InputLine() = default;

    /// Takes the terminal, draws the prompt, waits for a line and gives the terminal back.
    /// @param look What the prompt shows.
    /// @param listener Is told and asked meanwhile.
    /// @return The line, or why there is none.
    [[nodiscard]] virtual Input read(PromptLook const& look, InputListener& listener) = 0;

    /// Lets the user get a line back, with the arrow keys.
    /// @param line The line.
    virtual void remember(std::string const& line) = 0;
};

} // namespace endo::interactive
