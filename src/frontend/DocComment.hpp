// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <cstdint>
#include <string_view>
#include <vector>

#include <frontend/SourcePosition.hpp>

namespace endo::frontend
{

/// What a line starts with that describes the definition below it.
inline constexpr auto DocCommentMark = std::string_view { "///" };

/// @param lines A source; must outlive the result.
/// @param line The line of a definition, counted from 1.
/// @return The `///` lines directly above it, from their marks on, the first one first.
[[nodiscard]] inline std::vector<std::string_view> docCommentAbove(SourceLines const& lines, uint32_t line)
{
    auto found = std::vector<std::string_view> {};
    while (line > 1)
    {
        --line;
        auto text = lines.line(line);
        text.remove_prefix(std::min(text.find_first_not_of(" \t"), text.size()));
        if (!text.starts_with(DocCommentMark))
            break;
        found.push_back(text);
    }
    std::ranges::reverse(found);
    return found;
}

} // namespace endo::frontend
