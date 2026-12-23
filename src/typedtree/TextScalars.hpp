// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>

/// @file TextScalars.hpp
/// How the text form writes characters, strings and floats. Not part of the interface of the library.

namespace endo::typedtree::text
{

/// A character read from UTF-8.
struct Decoded
{
    char32_t character {}; ///< The character.
    std::size_t length {}; ///< The number of bytes it takes.
};

/// Reads the first character of a text.
/// @param text The text; not empty.
/// @return The character, or empty if the text does not start with valid UTF-8.
[[nodiscard]] std::optional<Decoded> decodeUtf8(std::string_view text) noexcept;

/// @param character A Unicode character.
/// @return The character in UTF-8.
[[nodiscard]] std::string encodeUtf8(char32_t character);

/// @return Whether strings of the text form must escape a character, besides `"` and `\`.
[[nodiscard]] constexpr bool isControl(char32_t character) noexcept
{
    return character < 0x20 || (character >= 0x7F && character <= 0x9F);
}

/// Writes a string literal.
/// @param value The string in UTF-8.
/// @return The string in quotes, with everything escaped that must be.
[[nodiscard]] std::string quote(std::string_view value);

/// The size of a floating point number.
enum class FloatWidth : uint8_t
{
    F32,
    F64,
};

/// Writes a float with the fewest digits that read back equal.
/// @param value The number; for F32 one that an `f32` holds exactly.
/// @param width Decides which digits are needed.
/// @return The number as Endo prints it. Does not depend on the locale.
[[nodiscard]] std::string formatFloat(double value, FloatWidth width);

/// Why a text is no float.
enum class FloatError : uint8_t
{
    Malformed,  ///< It is not written like one.
    OutOfRange, ///< It would become infinite, or zero although it is not.
};

/// @param text What stands where a number is expected.
/// @return Whether it is written as a float and not as an integer.
[[nodiscard]] bool isWrittenFloat(std::string_view text) noexcept;

/// Reads a float.
/// @param text The number as Endo prints it, or with more digits than needed.
/// @param width The size to round to.
/// @return The number. Does not depend on the locale.
[[nodiscard]] std::expected<double, FloatError> parseFloat(std::string_view text, FloatWidth width);

} // namespace endo::typedtree::text
