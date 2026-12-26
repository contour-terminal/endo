// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <ctime>
#include <functional>
#include <limits>
#include <ranges>

/// Measures time in tests.
namespace endo::frontend::testing
{

/// Counts the time that the processor works for this program, so that a machine with much else to do hardly
/// changes the result. Only on Windows, where std::clock() differs from the standard, it is the time that
/// passes.
class ProcessorTime
{
  public:
    /// @return The seconds since this object was made.
    [[nodiscard]] double seconds() const
    {
        return static_cast<double>(std::clock() - _start) / CLOCKS_PER_SEC;
    }

  private:
    std::clock_t _start = std::clock();
};

/// Measures how long a function takes, see ProcessorTime.
/// @param body The function. It is called three times.
/// @return The shortest time of the runs, in seconds.
[[nodiscard]] inline double timeOf(std::function<void()> const& body)
{
    constexpr auto Runs = 3;
    auto shortest = std::numeric_limits<double>::infinity();
    for ([[maybe_unused]] auto const run: std::views::iota(0, Runs))
    {
        auto const time = ProcessorTime {};
        body();
        shortest = std::min(shortest, time.seconds());
    }
    return shortest;
}

/// Compares times. Other programs on the same processor can slow down one of two measurements more than the
/// other, but time that really grows too fast does so at every attempt.
/// @param comparison Measures and compares. It is called again if it is not true.
/// @return Whether it was true once.
[[nodiscard]] inline bool isTrueOnce(std::function<bool()> const& comparison)
{
    constexpr auto Attempts = 5;
    return std::ranges::any_of(std::views::iota(0, Attempts), [&](int) { return comparison(); });
}

} // namespace endo::frontend::testing
