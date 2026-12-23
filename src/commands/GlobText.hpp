// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <string_view>

namespace endo::commands
{

/// Matches text against a shell glob pattern (for parameter expansion).
[[nodiscard]] inline bool globMatch(std::string_view text, std::string_view pattern)
{
    auto ti = size_t { 0 };
    auto pi = size_t { 0 };
    auto starIdx = std::string_view::npos;
    auto matchIdx = size_t { 0 };

    while (ti < text.size())
    {
        if (pi < pattern.size() && (pattern[pi] == '?' || pattern[pi] == text[ti]))
        {
            ++ti;
            ++pi;
        }
        else if (pi < pattern.size() && pattern[pi] == '*')
        {
            starIdx = pi;
            matchIdx = ti;
            ++pi;
        }
        else if (starIdx != std::string_view::npos)
        {
            pi = starIdx + 1;
            ++matchIdx;
            ti = matchIdx;
        }
        else
        {
            return false;
        }
    }

    while (pi < pattern.size() && pattern[pi] == '*')
        ++pi;

    return pi == pattern.size();
}

} // namespace endo::commands
