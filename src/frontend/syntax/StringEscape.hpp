// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <string>
#include <string_view>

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

/// @param text A text.
/// @return It as it is written in `"…"`.
[[nodiscard]] inline std::string escapedText(std::string_view text)
{
    auto result = std::string {};
    for (auto const character: text)
    {
        auto const* const escape = findRowIf(StringEscapes, [&](StringEscape const& row) {
            return row.is == std::string_view { &character, 1 };
        });
        if (escape != nullptr)
            result.append(1, '\\').append(1, escape->written);
        else
            result += character;
    }
    return result;
}

/// @param text A text.
/// @return It as it is written in `$"…"`.
[[nodiscard]] inline std::string interpolatedText(std::string_view text)
{
    auto result = std::string {};
    for (auto const character: escapedText(text))
        result.append(Braces.contains(character) ? 2 : 1, character);
    return result;
}

} // namespace endo::frontend::syntax
