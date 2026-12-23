// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <ctime>
#include <functional>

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
/// @param body The function. It is called twice.
/// @return The shorter time of the two runs, in seconds.
[[nodiscard]] inline double timeOf(std::function<void()> const& body)
{
    auto const measure = [&] {
        auto const time = ProcessorTime {};
        body();
        return time.seconds();
    };
    auto const first = measure();
    return std::min(first, measure());
}

} // namespace endo::frontend::testing
