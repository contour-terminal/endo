// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <variant>

#include <libunicode/utf8.h>

namespace endo::frontend
{

/// Some editors put this in front of a file. It is not part of the first line.
inline constexpr auto ByteOrderMark = std::string_view { "\uFEFF" };

/// What stands for a byte that is not part of any character.
inline constexpr char32_t ReplacementCharacter = U'\uFFFD';

/// @param character A byte of a text.
/// @return Whether it is a digit of ASCII.
[[nodiscard]] constexpr bool isDigit(char character) noexcept
{
    return character >= '0' && character <= '9';
}

/// @param character A byte of a text.
/// @return Whether it is a letter of ASCII.
[[nodiscard]] constexpr bool isLetter(char character) noexcept
{
    return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z');
}

/// What a character does to the look of a text.
enum class CharacterLook : uint8_t
{
    Ordinary,        ///< Nothing special.
    CurlyQuote,      ///< It is a quote for prose, which looks like one of the language.
    Invisible,       ///< It shows nothing.
    DirectionChange, ///< It shows nothing and can move the text behind it to another place.
};

/// A row of the table of characters that do not look like what they are.
struct CharacterRange
{
    char32_t first;     ///< The first character.
    char32_t last;      ///< The last character.
    CharacterLook look; ///< What they do.
};

inline constexpr auto DeceptiveCharacters = std::array {
    CharacterRange { .first = 0x2018, .last = 0x2019, .look = CharacterLook::CurlyQuote },
    CharacterRange { .first = 0x201C, .last = 0x201D, .look = CharacterLook::CurlyQuote },
    CharacterRange { .first = 0x200B, .last = 0x200F, .look = CharacterLook::Invisible },
    CharacterRange { .first = 0x2060, .last = 0x2060, .look = CharacterLook::Invisible },
    CharacterRange { .first = 0xFEFF, .last = 0xFEFF, .look = CharacterLook::Invisible },
    CharacterRange { .first = 0x061C, .last = 0x061C, .look = CharacterLook::DirectionChange },
    CharacterRange { .first = 0x202A, .last = 0x202E, .look = CharacterLook::DirectionChange },
    CharacterRange { .first = 0x2066, .last = 0x2069, .look = CharacterLook::DirectionChange },
};

/// @param character A character.
/// @return What it does to the look of a text.
[[nodiscard]] constexpr CharacterLook lookOf(char32_t character) noexcept
{
    for (auto const& range: DeceptiveCharacters)
        if (character >= range.first && character <= range.last)
            return range.look;
    return CharacterLook::Ordinary;
}

/// A character and the bytes it was read from.
struct DecodedCharacter
{
    char32_t value;     ///< The character; ReplacementCharacter for a byte that is no UTF-8.
    std::size_t length; ///< The number of its bytes; 1 for a byte that is no UTF-8.
};

/// Reads the first character of a text and never looks behind its end. Counts characters like the
/// lexer does.
/// @param text The text; not empty.
[[nodiscard]] inline DecodedCharacter firstCharacterOf(std::string_view text) noexcept
{
    auto state = unicode::utf8_decoder_state {};
    for (auto const byte: text)
    {
        auto const result = unicode::from_utf8(state, static_cast<uint8_t>(byte));
        if (auto const* const success = std::get_if<unicode::Success>(&result))
            return { .value = success->value, .length = state.currentLength };
        if (std::holds_alternative<unicode::Invalid>(result))
            break;
    }
    return { .value = ReplacementCharacter, .length = 1 };
}

} // namespace endo::frontend
