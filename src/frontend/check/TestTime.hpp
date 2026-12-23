// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <ctime>
#include <functional>
#include <limits>
#include <ranges>

/// Helpers for tests that measure time.
namespace endo::frontend::testing
{

/// @return The time that this process has used the processor so far, in seconds. While other programs run
///         instead, it stands still.
[[nodiscard]] inline double processorTime()
{
    return static_cast<double>(std::clock()) / CLOCKS_PER_SEC;
}

/// Measures the time of a function. It is the time of the processor, and the shortest of three runs, so that
/// other programs hardly matter.
/// @return The time in seconds.
[[nodiscard]] inline double timeOf(std::function<void()> const& body)
{
    constexpr auto Runs = 3;
    auto shortest = std::numeric_limits<double>::infinity();
    for ([[maybe_unused]] auto const run: std::views::iota(0, Runs))
    {
        auto const start = processorTime();
        body();
        shortest = std::min(shortest, processorTime() - start);
    }
    return shortest;
}

} // namespace endo::frontend::testing
