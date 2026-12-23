// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <thread>

#include <runtime/natives/Clock.hpp>

namespace endo::runtime::natives
{

namespace
{
    /// How long Ctrl-C may go unnoticed.
    constexpr auto LongestPause = int64_t { 50 };

    /// A number to start a sequence with.
    uint64_t seedFrom(core::IRandom& source)
    {
        auto bytes = std::array<std::byte, sizeof(uint64_t)> {};
        source.fill(bytes);
        return std::bit_cast<uint64_t>(bytes);
    }
} // namespace

void ThreadPauser::pause(std::chrono::milliseconds duration)
{
    std::this_thread::sleep_for(duration);
}

DateTime Clock::now() const
{
    return dateTimeFromEpoch(
        std::chrono::floor<std::chrono::seconds>(_wall.now()).time_since_epoch().count());
}

int64_t Clock::millisecondsSince(core::SteadyTimePoint start) const
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(_steady->now() - start).count();
}

WaitEnd Clock::sleep(int64_t milliseconds, StopQuestion const& stop) const
{
    // Compares what has passed, since a point in time so far away may not fit the clock.
    auto const start = mark();
    auto elapsed = int64_t { 0 };
    while (elapsed < milliseconds)
    {
        if (stop())
            return WaitEnd::Stopped;
        _pauser->pause(std::chrono::milliseconds { std::min(milliseconds - elapsed, LongestPause) });
        elapsed = millisecondsSince(start);
    }
    return WaitEnd::Elapsed;
}

RandomNumbers::RandomNumbers(core::IRandom& source): _engine { seedFrom(source) }
{
}

int64_t RandomNumbers::between(int64_t first, int64_t last)
{
    auto const [low, high] = std::minmax(first, last);
    return std::uniform_int_distribution<int64_t> { low, high }(_engine);
}

} // namespace endo::runtime::natives
