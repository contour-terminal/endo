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
#include <frontend/syntax/Dialect.hpp>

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
    Escape,    ///< At the prompt, a backslash in front of a character that has no meaning to take away.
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

/// How many bytes a `\` takes together with the character whose meaning it takes away.
inline constexpr auto EscapeLength = std::size_t { 2 };

/// A `\` at the end of a line of the prompt. Both disappear, so that the command goes on in the next line.
inline constexpr auto LineContinuation = std::string_view { "\\\n" };

/// @param text What stands in a word from some place on.
/// @return Whether a `\` is next that makes plain text of the character behind it. In front of a letter or a
///         digit it does not, since that is a path of Windows or a mistake.
[[nodiscard]] bool startsEscape(std::string_view text) noexcept;

/// @param text A word, and whatever follows it.
/// @param position Where it stands.
/// @param dialect Whose rules it follows.
/// @return Whether a word is `NAME=` with a path from a drive behind it, as in `export X=C:\dir\`. A `\` at
///         its end separates folders, so it joins no line.
[[nodiscard]] bool isDriveValue(std::string_view word) noexcept;

/// @return Whether a `\` takes the meaning of the character behind it. In a path from a drive, such as
///         `C:\Users`, it separates folders at the prompt, too.
[[nodiscard]] bool hasEscapes(std::string_view text, WordPosition position, Dialect dialect) noexcept;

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
/// @param dialect Whose rules it follows.
/// @return The first mistake, or nothing.
[[nodiscard]] std::optional<WordMistake> findWordMistake(std::string_view text,
                                                         WordPosition position,
                                                         Dialect dialect);

/// Divides a bare word into its parts.
/// @param text The word.
/// @param range Where it stands in the source.
/// @param position Where it stands in the argument.
/// @param dialect Whose rules it follows.
/// @return The parts; together they are the whole word. A character behind a `\` is a Quoted part, which has
///         the character as its text and no value yet.
[[nodiscard]] std::vector<WordPart> splitWord(std::string_view text,
                                              SourceRange range,
                                              WordPosition position,
                                              Dialect dialect = Dialect::File);

} // namespace endo::frontend::syntax
