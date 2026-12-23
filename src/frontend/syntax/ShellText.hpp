// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

/// Reads small parts of commands as a shell does, to suggest what files write instead. A suggestion will be
/// pasted, so it parses and means the same. Where that is not certain, there is none, or one with `…`.
namespace endo::frontend::syntax
{

/// @param text A text.
/// @return A string of the language with this value.
[[nodiscard]] std::string quotedText(std::string_view text);

/// @param source The source from the start of a word on.
/// @return What a shell passes to the program for a word with quotes and backslashes; nothing if it would
/// replace
///         something in it, and if a backslash stands before a letter or digit, which looks like a path of
///         Windows.
[[nodiscard]] std::optional<std::string> textOfShellWord(std::string_view source);

/// @param source The source from `$'` on.
/// @return The value of the string `$'…'`, or nothing if it is not known.
[[nodiscard]] std::optional<std::string> textOfDollarString(std::string_view source);

/// Where the value of a variable comes from.
enum class VariableOrigin : uint8_t
{
    File,        ///< It is a name in the file.
    Environment, ///< It is a variable of the environment; as in a shell, a missing one is empty.
};

/// @param name The name of a variable.
/// @param origin Where its value comes from.
/// @return An expression for the value.
[[nodiscard]] std::string variableExpression(std::string_view name, VariableOrigin origin);

/// What a shell reads a word as.
enum class ShellWordRole : uint8_t
{
    Argument,   ///< Only a `~` at the start is a home directory.
    Assignment, ///< The value in `NAME=value`, in which also a `~` behind a `:` is one.
};

/// @param word A word without blanks.
/// @param role What it is.
/// @param origin Where the values of its variables come from.
/// @return The interpolated string that stands for the same text; nothing if there is something else in the
/// word that
///         a shell would replace.
[[nodiscard]] std::optional<std::string> interpolationOf(std::string_view word,
                                                         ShellWordRole role,
                                                         VariableOrigin origin);

/// A command in `$(…)` or between backticks.
struct ShellSubstitution
{
    std::string expression; ///< What files write instead, such as `(& date)?`; empty if there is no command.
    bool isAlone = false;   ///< Whether its end is known, and no word goes on there.
};

/// Where a substitution stands.
enum class SubstitutionPlace : uint8_t
{
    Code,         ///< In no string.
    PlainString,  ///< In `"…"`.
    Interpolated, ///< In `$"…"`, where a `{` starts a value.
};

/// @param source The source from a `$(` or a backtick on, to the end of the line or further.
/// @param place Where it stands.
/// @return What files write instead.
[[nodiscard]] ShellSubstitution readSubstitution(std::string_view source, SubstitutionPlace place);

} // namespace endo::frontend::syntax
