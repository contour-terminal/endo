// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

#include <frontend/Utf8.hpp>

/// Reads small pieces of a line at the prompt, before it is known what the line is. So this cannot use the
/// tokens, which differ between commands and expressions. All texts are one line.
namespace endo::frontend::syntax
{

/// The blanks of a line.
inline constexpr auto Blanks = std::string_view { " \t\r" };
/// What ends a word of a command, quotes included.
inline constexpr auto WordEnds = std::string_view { " \t\r;|&<>()\"'" };

/// @return A text without the blanks at its start.
[[nodiscard]] std::string_view withoutBlanks(std::string_view text) noexcept;

/// @param line The text of a line.
/// @return How far its first other character is indented. A tab goes to the next multiple of four.
[[nodiscard]] uint32_t widthOfIndentation(std::string_view line) noexcept;

/// @return A text without the blanks at its end.
[[nodiscard]] std::string_view withoutBlanksBehind(std::string_view text) noexcept;

/// @return Whether a text starts with a blank or is empty.
[[nodiscard]] bool startsWithBlank(std::string_view text) noexcept;

/// @return Whether a byte belongs to a name. Letters outside of ASCII have several such bytes.
[[nodiscard]] constexpr bool isNameByte(char byte) noexcept
{
    constexpr auto LastOfAscii = 0x7F;
    return isLetter(byte) || isDigit(byte) || byte == '_' || static_cast<unsigned char>(byte) > LastOfAscii;
}

/// @return The name without dots that a text starts with; empty if it starts with none.
[[nodiscard]] std::string_view simpleName(std::string_view text) noexcept;

/// @return The `gc` or `own` that a text starts with in front of `type`: the declaration of a type whose
/// values
///         can reach themselves, or have one owner. Empty for all else: there, the word is a name or a
///         program.
[[nodiscard]] std::string_view markOfType(std::string_view text) noexcept;

/// @return The names with dots between them that a text starts with.
[[nodiscard]] std::string_view dottedName(std::string_view text) noexcept;

/// @return The word of a command that a text starts with.
[[nodiscard]] std::string_view wordOf(std::string_view text) noexcept;

/// @return What a shell would replace at the start of a text: a variable, `$(`, a backtick and the like.
///         Empty if there is nothing, as for the `$` of `5 $`.
[[nodiscard]] std::string_view replacedAtStart(std::string_view text) noexcept;

/// @return The name of a variable that a text starts with; empty if it starts with none.
[[nodiscard]] std::string_view variableName(std::string_view text) noexcept;

/// @param name The name of a variable.
/// @return Whether other shells set it themselves. `$NAME` is a mistake for it, even if the environment has
/// it.
[[nodiscard]] bool isVariableOfOtherShells(std::string_view name) noexcept;

/// @return The length of the `$(…)` that a text starts with; nothing if there is none, or if it is not
///         closed.
[[nodiscard]] std::optional<std::size_t> substitutionLength(std::string_view text);

/// @return The operator that a text starts with; empty if there is none.
[[nodiscard]] std::string_view operatorOf(std::string_view text) noexcept;

/// @return The operator that a text starts with, if a blank or the end of the line follows it.
[[nodiscard]] std::string_view operatorBeforeBlank(std::string_view text) noexcept;

/// @param text The text of a line, up to its end.
/// @return Whether a `\` at the end continues a command in the next line. In a path from a drive, such as
///         `C:\Users\`, it does not.
[[nodiscard]] bool isContinuedBelow(std::string_view text) noexcept;

/// @param text The text of a line.
/// @return Whether the line is a comment: `#`, or `//` with a blank behind it. In the words of a command,
/// `//` is
///         an argument.
[[nodiscard]] bool startsLineComment(std::string_view text) noexcept;

/// @return Whether a part ends where a text starts. A single `&` is not looked at.
[[nodiscard]] bool endsPart(std::string_view text) noexcept;

/// @return Whether a text starts with a string of the language.
[[nodiscard]] bool startsWithString(std::string_view text) noexcept;

/// @param text A text that starts with a string.
/// @return The length of the string, with its quotes; that of the text if it is not closed.
[[nodiscard]] std::size_t stringLength(std::string_view text);

/// @param text What stands behind the first quote of a `"…"`. It can have several lines.
/// @return The number of bytes up to the quote that closes it, which is not one behind a `\` or in a `$(…)`;
///         nothing if there is none.
[[nodiscard]] std::optional<std::size_t> quotedLength(std::string_view text);

/// Looks for something outside of strings and brackets.
/// @param text The text to look through.
/// @param matches Tells for the text from one place on whether it is there.
/// @return The number of bytes in front of the first such place; the size of the text if there is none.
template <typename Predicate>
[[nodiscard]] std::size_t findOutside(std::string_view text, Predicate const& matches)
{
    auto position = std::size_t { 0 };
    auto depth = std::size_t { 0 };
    while (position < text.size())
    {
        auto const rest = text.substr(position);
        if (depth == 0 && matches(rest))
            return position;
        if (rest.front() == '"' || rest.front() == '\'')
        {
            position += stringLength(rest);
            continue;
        }
        if (std::string_view { "([{" }.contains(rest.front()))
            ++depth;
        else if (std::string_view { ")]}" }.contains(rest.front()) && depth > 0)
            --depth;
        position += rest.front() == '\\' ? 2 : 1;
    }
    return text.size();
}

/// @return The text up to the end of its part, without blanks at the end.
[[nodiscard]] std::string_view partOf(std::string_view text);

/// @return The text up to a `|` of its part, but not up to a `|>`; the whole part if there is none.
[[nodiscard]] std::string_view stageOf(std::string_view text);

/// @return The length of the number that a text starts with, with its unit; 0 if it starts with none.
[[nodiscard]] std::size_t numberLength(std::string_view text);

/// @return Whether an operand of a command is exactly one text. `$NAME` can be none, and `$(…)`, a
/// pattern
///         or `...list` several.
[[nodiscard]] bool isOneText(std::string_view operand);

} // namespace endo::frontend::syntax
