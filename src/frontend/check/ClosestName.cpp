// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstddef>
#include <ranges>
#include <string_view>
#include <utility>
#include <vector>

#include <frontend/check/ClosestName.hpp>

namespace endo::frontend
{

namespace
{
    /// So many letters of a name stand for each one that may be wrong.
    constexpr auto LettersPerMistake = std::size_t { 3 };

    /// Longer names are not compared, since the time grows with the square of the length.
    constexpr auto MaxLength = std::size_t { 64 };
} // namespace

std::size_t distanceBetween(std::string_view left, std::string_view right, std::size_t limit)
{
    if (std::max(left.size(), right.size()) - std::min(left.size(), right.size()) > limit)
        return limit + 1;

    // Each row holds the distances of one start of `left` to all starts of `right`.
    auto const columns = right.size() + 1;
    auto beforePrevious = std::vector<std::size_t>(columns);
    auto previous = std::views::iota(std::size_t { 0 }, columns) | std::ranges::to<std::vector>();
    auto current = std::vector<std::size_t>(columns);
    for (auto const row: std::views::iota(std::size_t { 1 }, left.size() + 1))
    {
        current[0] = row;
        for (auto const column: std::views::iota(std::size_t { 1 }, columns))
        {
            auto const isSame = left[row - 1] == right[column - 1];
            auto const replaced = previous[column - 1] + (isSame ? 0 : 1);
            current[column] = std::min({ previous[column] + 1, current[column - 1] + 1, replaced });
            if (row > 1 && column > 1 && left[row - 1] == right[column - 2]
                && left[row - 2] == right[column - 1])
                current[column] = std::min(current[column], beforePrevious[column - 2] + 1);
        }
        if (std::ranges::min(current) > limit)
            return limit + 1;
        std::swap(beforePrevious, previous);
        std::swap(previous, current);
    }
    return previous.back();
}

ClosestName::ClosestName(std::string_view name):
    _name { name }, _limit { name.size() > MaxLength ? 0 : (name.size() / LettersPerMistake) + 1 }
{
}

void ClosestName::consider(std::string_view candidate)
{
    if (_limit <= 1 || candidate.size() > MaxLength || candidate == _name)
        return;
    if (auto const distance = distanceBetween(_name, candidate, _limit - 1); distance < _limit)
    {
        _limit = distance;
        _best = candidate;
    }
}

} // namespace endo::frontend
