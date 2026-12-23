// SPDX-License-Identifier: Apache-2.0
#pragma once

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
