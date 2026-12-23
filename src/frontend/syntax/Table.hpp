// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <functional>
#include <string>
#include <string_view>

namespace endo::frontend::syntax
{

/// Looks for a row of a table.
/// @param table The table; a range whose elements stay where they are.
/// @param matches Tells whether a row is the right one.
/// @return The first such row, or null.
template <typename Table, typename Predicate>
[[nodiscard]] constexpr auto findRowIf(Table const& table, Predicate const& matches) noexcept
    -> Table::value_type const*
{
    for (auto const& row: table)
        if (matches(row))
            return &row;
    return nullptr;
}

/// Looks for a row of a table.
/// @param table The table; a range whose elements stay where they are.
/// @param key What the row has to hold.
/// @param member The member that holds it.
/// @return The first such row, or null.
template <typename Table, typename Key, typename Member>
[[nodiscard]] constexpr auto findRow(Table const& table, Key const& key, Member member) noexcept
    -> Table::value_type const*
{
    return findRowIf(table, [&](auto const& row) { return std::invoke(member, row) == key; });
}

/// Fills in a text of a table.
/// @param pattern The text.
/// @param text What stands in place of each `{}` in it.
/// @return The result.
[[nodiscard]] inline std::string filled(std::string_view pattern, std::string_view text)
{
    constexpr auto Hole = std::string_view { "{}" };
    auto result = std::string {};
    auto hole = pattern.find(Hole);
    while (hole != std::string_view::npos)
    {
        result += pattern.substr(0, hole);
        result += text;
        pattern.remove_prefix(hole + Hole.size());
        hole = pattern.find(Hole);
    }
    result += pattern;
    return result;
}

} // namespace endo::frontend::syntax
