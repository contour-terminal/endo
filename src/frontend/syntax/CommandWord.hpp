// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/syntax/Command.hpp>

/// Bare words of commands: what is special in them, and what a shell would read differently.
namespace endo::frontend::syntax
{

/// Where a bare word stands in an argument, which can consist of several words and strings.
enum class WordPosition : uint8_t
{
    Start,        ///< At its start.
    BehindString, ///< Directly behind a string. There a `~` is text.
};

/// What a word is to a command.
enum class CommandPart : uint8_t
{
    Program,  ///< The name of a program. It cannot be a value in parentheses.
    Argument, ///< An argument.
    Target,   ///< The target of a redirect.
};

/// The mistakes in a bare word that need different hints.
enum class WordMistakeKind : uint8_t
{
    Other,     ///< The hint is always the same.
    Backslash, ///< A backslash that a shell would remove. Often, the hint can show the whole word.
};

/// What is wrong with a bare word.
struct WordMistake
{
    WordMistakeKind kind;     ///< Which mistake it is.
    std::string_view message; ///< What is wrong.
    std::string_view hint;    ///< What to write instead.
};

/// @param text A text.
/// @return Whether it can be the name of an environment variable.
[[nodiscard]] bool isVariableName(std::string_view text) noexcept;

/// @param text A word.
/// @return Whether it is a path of Windows from its root, in which a backslash can only be a separator.
[[nodiscard]] bool isWindowsPath(std::string_view text) noexcept;

/// @param text A bare word and what follows it.
/// @param index The place of a `]` in the word.
/// @return Whether the `]` is the first character of a set, as in `[]x]` and `[!]x]`, and not the end of one:
///         another `]` closes the set, in the same word and the same part of a path.
[[nodiscard]] bool isFirstInSet(std::string_view text, std::size_t index) noexcept;

/// @param text A bare word.
/// @return Whether it ends with a set that has only a `]`: `[]]`, `[!]]` or `[^]]`.
[[nodiscard]] bool endsWithBracketSet(std::string_view text) noexcept;

/// Looks for something in a bare word that a shell would read differently.
/// @param text The word.
/// @param position Where it stands.
/// @return The first mistake, or nothing.
[[nodiscard]] std::optional<WordMistake> findWordMistake(std::string_view text, WordPosition position);

/// Divides a bare word into its parts.
/// @param text The word.
/// @param range Where it stands in the source.
/// @param position Where it stands in the argument.
/// @return The parts; together they are the whole word.
[[nodiscard]] std::vector<WordPart> splitWord(std::string_view text,
                                              SourceRange range,
                                              WordPosition position);

} // namespace endo::frontend::syntax
