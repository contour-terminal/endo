// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <format>
#include <ranges>
#include <string>

/// Sources beyond the limits of the lowering.
namespace endo::frontend::testing
{

/// @return A correct source that the lowering does not support because of a limit that stays: the `let` in
/// line
///         2 takes apart more than 64 names.
[[nodiscard]] inline std::string sourceBeyondALimit()
{
    auto names = std::string {};
    auto values = std::string {};
    for (auto const index: std::views::iota(0, 65))
    {
        auto const* const separator = index == 0 ? "" : ", ";
        names += std::format("{}n{}", separator, index);
        values += std::format("{}{}", separator, index);
    }
    auto uses = std::string {};
    for (auto const index: std::views::iota(0, 65))
        uses += std::format("    println n{}\n", index);
    return std::format("let f () =\n    let ({}) = ({})\n{}", names, values, uses);
}

} // namespace endo::frontend::testing
