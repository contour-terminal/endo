// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

/// The built-in functions of Endo that need no operating system, as plain C++. Every text they take has to
/// be valid UTF-8, and every text they return is.
namespace endo::runtime::natives
{

/// The most bytes that replace(), join() and repeat() return, whose results can be far larger than what they
/// are given: as many as an array of 32-bit length surely holds.
inline constexpr auto MaxTextSize = std::size_t { 0x7FFF'FFFF };

/// @param text A text.
/// @return It without the spaces, tabs, line feeds and carriage returns at its start and end.
[[nodiscard]] std::string trim(std::string_view text);

/// @param text A text.
/// @return It with the letters `A` to `Z`, and no others, in lower case.
[[nodiscard]] std::string toLower(std::string_view text);

/// @param text A text.
/// @return It with the letters `a` to `z`, and no others, in upper case.
[[nodiscard]] std::string toUpper(std::string_view text);

/// @param part What to look for.
/// @param text Where.
/// @return Whether @p part occurs in @p text; an empty one always does.
[[nodiscard]] bool contains(std::string_view part, std::string_view text);

/// @param start What to look for.
/// @param text Where.
/// @return Whether @p text starts with @p start.
[[nodiscard]] bool startsWith(std::string_view start, std::string_view text);

/// @param end What to look for.
/// @param text Where.
/// @return Whether @p text ends with @p end.
[[nodiscard]] bool endsWith(std::string_view end, std::string_view text);

/// Replaces all occurrences, from left to right, without looking again at what was put in.
/// @param part What to replace; if it is empty, nothing is replaced.
/// @param replacement What to put in.
/// @param text Where.
/// @return The new text, or nothing if it would have more than MaxTextSize bytes.
[[nodiscard]] std::optional<std::string> replace(std::string_view part,
                                                 std::string_view replacement,
                                                 std::string_view text);

/// @param separator What stands between the parts.
/// @param text What to split.
/// @return The parts, which can be empty; for an empty separator, the graphemes of @p text.
[[nodiscard]] std::vector<std::string> split(std::string_view separator, std::string_view text);

/// @param text A text.
/// @return Its lines, each without its line feed and one carriage return at its end.
[[nodiscard]] std::vector<std::string> lines(std::string_view text);

/// @param separator What to put between two texts.
/// @param texts The texts.
/// @return All of them in one, or nothing if it would have more than MaxTextSize bytes.
[[nodiscard]] std::optional<std::string> join(std::string_view separator, std::span<std::string const> texts);

/// @param count How many times; 0 and less give an empty text.
/// @param text What to repeat.
/// @return The text, or nothing if it would have more than MaxTextSize bytes.
[[nodiscard]] std::optional<std::string> repeat(int64_t count, std::string_view text);

/// @param text A text.
/// @return Its bytes in UTF-8, each from 0 to 255.
[[nodiscard]] std::vector<int64_t> bytes(std::string_view text);

/// @param text A text.
/// @return The numbers of its code points.
[[nodiscard]] std::vector<int64_t> codepoints(std::string_view text);

/// @param text A text.
/// @return Its extended grapheme clusters.
[[nodiscard]] std::vector<std::string> graphemes(std::string_view text);

/// @param text A text.
/// @return The number of its extended grapheme clusters.
[[nodiscard]] int64_t graphemeLength(std::string_view text);

/// @param text An optional `-` and decimal digits.
/// @return The number, or why there is none.
[[nodiscard]] std::expected<int64_t, std::string> parseI64(std::string_view text);

/// @param text An optional `-` and digits, then optionally a point with digits, then optionally an `e` or `E`
///             with an optional sign and digits; or `nan`, `inf` or `-inf`.
/// @return The nearest `f64`, or why there is none. Does not depend on the locale.
[[nodiscard]] std::expected<double, std::string> parseF64(std::string_view text);

/// @param separator What to put between each three digits, counted from the right.
/// @param number The number.
/// @return Its text.
[[nodiscard]] std::string formatNumber(std::string_view separator, int64_t number);

/// @param first A text of one code point.
/// @param last A text of one code point.
/// @return The characters from @p first to @p last by their code points, without the surrogates; none if a
///         text is not one code point.
[[nodiscard]] std::vector<std::string> charRange(std::string_view first, std::string_view last);

/// @param bits The permissions of a file, of which the lowest 9 bits count.
/// @return Them as `rwxr-xr-x`.
[[nodiscard]] std::string formatMode(int64_t bits);

/// @param bits The permissions of a file.
/// @return Whether the owner, the group or others may read.
[[nodiscard]] bool isReadable(int64_t bits);

/// @param bits The permissions of a file.
/// @return Whether the owner, the group or others may write.
[[nodiscard]] bool isWritable(int64_t bits);

/// @param bits The permissions of a file.
/// @return Whether the owner, the group or others may execute.
[[nodiscard]] bool isExecutable(int64_t bits);

} // namespace endo::runtime::natives
