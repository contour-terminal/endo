// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace endo::agentmode
{

/// Takes out what could steer the terminal, such as escape sequences that a model has read in a file.
/// @param text UTF-8.
/// @return It without control characters, but for line breaks and tabs.
[[nodiscard]] inline std::string withoutControls(std::string_view text)
{
    auto result = std::string {};
    result.reserve(text.size());
    for (auto const each: text)
    {
        auto const byte = static_cast<std::uint8_t>(each);
        if ((byte < 0x20 && each != '\n' && each != '\t') || byte == 0x7f)
            continue;
        // U+0080 to U+009F are control characters, too: U+009B begins a sequence as ESC [ does.
        if (byte >= 0x80 && byte < 0xa0 && result.ends_with('\xc2'))
            result.pop_back();
        else
            result += each;
    }
    return result;
}

} // namespace endo::agentmode
