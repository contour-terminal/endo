// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <ranges>
#include <string>
#include <string_view>

#include <frontend/Utf8.hpp>
#include <frontend/syntax/Table.hpp>

/// What stands for something else in strings.
namespace endo::frontend::syntax
{

/// What a backslash and a character stand for in a string.
struct StringEscape
{
    char written;        ///< The character behind the backslash.
    std::string_view is; ///< What both stand for.
};

/// The escapes of `"…"` and `$"…"`.
constexpr auto StringEscapes = std::array {
    StringEscape { .written = '"', .is = "\"" }, StringEscape { .written = '\\', .is = "\\" },
    StringEscape { .written = 'n', .is = "\n" }, StringEscape { .written = 't', .is = "\t" },
    StringEscape { .written = 'r', .is = "\r" }, StringEscape { .written = '$', .is = "$" },
    StringEscape { .written = '`', .is = "`" },
};

/// The braces, which start and end a value in an interpolated string. Doubled, or behind a backslash,
/// they are text.
constexpr auto Braces = std::string_view { "{}" };

/// How the code point of a character starts: `\u{e9}` is `é`.
constexpr auto CodePointStart = std::string_view { "\\u{" };

/// What can be wrong behind a backslash.
enum class EscapeMistake : uint8_t
{
    Unknown,        ///< It starts no escape.
    NoBrace,        ///< `\u` without a brace.
    NotClosed,      ///< The closing brace is missing.
    OtherCharacter, ///< Something else than a digit stands in the braces.
    NoDigits,       ///< `\u{}`
    TooManyDigits,  ///< More than six.
    Surrogate,      ///< Half of a pair of UTF-16.
    TooLarge,       ///< Behind the last code point.
};

/// A `\u{…}`.
struct CodePointEscape
{
    std::string_view digits;                       ///< The hexadecimal digits behind the brace.
    std::size_t length;                            ///< How many bytes belong to it, also if it is wrong.
    std::expected<char32_t, EscapeMistake> result; ///< The character, or what is wrong.
};

/// @param digits Hexadecimal digits.
/// @return The character with this code point, or what is wrong.
[[nodiscard]] inline std::expected<char32_t, EscapeMistake> characterWithNumber(
    std::string_view digits) noexcept
{
    constexpr auto MaxDigits = std::size_t { 6 };
    constexpr auto Hexadecimal = 16;
    constexpr auto FirstSurrogate = uint32_t { 0xD800 };
    constexpr auto LastSurrogate = uint32_t { 0xDFFF };
    constexpr auto LastCharacter = uint32_t { 0x10FFFF };
    if (digits.empty())
        return std::unexpected { EscapeMistake::NoDigits };
    if (digits.size() > MaxDigits)
        return std::unexpected { EscapeMistake::TooManyDigits };
    auto number = uint32_t { 0 };
    std::from_chars(digits.data(), digits.data() + digits.size(), number, Hexadecimal);
    if (number >= FirstSurrogate && number <= LastSurrogate)
        return std::unexpected { EscapeMistake::Surrogate };
    if (number > LastCharacter)
        return std::unexpected { EscapeMistake::TooLarge };
    return static_cast<char32_t>(number);
}

/// @param source The source of a string from a `\u` on.
/// @return What stands there.
[[nodiscard]] inline CodePointEscape readCodePoint(std::string_view source) noexcept
{
    constexpr auto NameLength = CodePointStart.size() - 1;
    if (!source.starts_with(CodePointStart))
        return { .digits = {}, .length = NameLength, .result = std::unexpected { EscapeMistake::NoBrace } };

    auto const inside = source.substr(CodePointStart.size());
    auto const isHexadecimal = [](char character) {
        return isDigit(character) || (character >= 'a' && character <= 'f')
               || (character >= 'A' && character <= 'F');
    };
    auto const digits = inside.substr(
        0, static_cast<std::size_t>(std::ranges::distance(inside | std::views::take_while(isHexadecimal))));
    auto const length = CodePointStart.size() + digits.size();
    auto const behind = inside.substr(digits.size());
    if (behind.starts_with('}'))
        return { .digits = digits, .length = length + 1, .result = characterWithNumber(digits) };

    // Two braces are one that is text, in an interpolated string.
    if (digits.empty() && behind.starts_with('{'))
        return { .digits = digits,
                 .length = NameLength,
                 .result = std::unexpected { EscapeMistake::OtherCharacter } };
    auto const end = behind.find_first_of("}{\"\\$` \t\n");
    auto const isClosed = end != std::string_view::npos && behind[end] == '}';
    return { .digits = digits,
             .length = length,
             .result =
                 std::unexpected { isClosed ? EscapeMistake::OtherCharacter : EscapeMistake::NotClosed } };
}

/// @param character A character.
/// @return It as `\u{…}`.
[[nodiscard]] inline std::string codePointText(char32_t character)
{
    return std::format("{}{:x}}}", CodePointStart, static_cast<uint32_t>(character));
}

/// @param character A character.
/// @return Whether it is a control character.
[[nodiscard]] constexpr bool isControl(char32_t character) noexcept
{
    constexpr auto LastOfFirstRange = char32_t { 0x1F };
    constexpr auto FirstOfSecondRange = char32_t { 0x7F };
    constexpr auto LastOfSecondRange = char32_t { 0x9F };
    return character <= LastOfFirstRange
           || (character >= FirstOfSecondRange && character <= LastOfSecondRange);
}

/// @param character A character.
/// @return Whether a string that a hint suggests cannot have it as it is: it does not show, or it moves the
///         text behind it.
[[nodiscard]] constexpr bool isHidden(char32_t character) noexcept
{
    return isControl(character) || lookOf(character) == CharacterLook::DirectionChange;
}

/// @param text A text.
/// @return Whether a character of it is hidden.
[[nodiscard]] inline bool hasHidden(std::string_view text) noexcept
{
    while (!text.empty())
    {
        auto const [character, length] = firstCharacterOf(text);
        if (isHidden(character))
            return true;
        text.remove_prefix(length);
    }
    return false;
}

/// @param text A text.
/// @return It as it is written in `"…"`. Hidden characters are escapes too.
[[nodiscard]] inline std::string escapedText(std::string_view text)
{
    auto result = std::string {};
    while (!text.empty())
    {
        auto const [character, length] = firstCharacterOf(text);
        auto const written = text.substr(0, length);
        if (auto const* const escape = findRow(StringEscapes, written, &StringEscape::is))
            result.append(1, '\\').append(1, escape->written);
        else if (isHidden(character))
            result += codePointText(character);
        else
            result += written;
        text.remove_prefix(length);
    }
    return result;
}

/// @param text A text.
/// @return It as it is written in `$"…"`.
[[nodiscard]] inline std::string interpolatedText(std::string_view text)
{
    // The braces first: those of `\u{…}` are not text.
    auto doubled = std::string {};
    for (auto const character: text)
        doubled.append(Braces.contains(character) ? 2 : 1, character);
    return escapedText(doubled);
}

} // namespace endo::frontend::syntax
