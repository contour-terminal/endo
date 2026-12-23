// SPDX-License-Identifier: Apache-2.0
#include <core/Clock.hpp>
#include <core/platform/Clock.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdint>
#include <limits>
#include <ranges>
#include <set>

#include <runtime/natives/Clock.hpp>

using namespace endo::runtime;
using namespace std::chrono_literals;
using natives::WaitEnd;

namespace
{

/// Lets the time of a clock pass that a test sets, a little less than asked for.
class ManualPauser final: public natives::Pauser
{
  public:
    explicit ManualPauser(core::ManualClock& clock) noexcept: _clock { &clock } {}

    void pause(std::chrono::milliseconds duration) override
    {
        _clock->advance(duration > 1ms ? duration - 1ms : duration);
    }

  private:
    core::ManualClock* _clock;
};

/// A clock whose time a test sets.
struct Fixture
{
    core::ManualClock steady;
    core::platform::ManualWallClock wall;
    ManualPauser pauser { steady };
    natives::Clock clock { steady, wall, pauser };

    Fixture() = default;
};

} // namespace

TEST_CASE("natives.Clock.now")
{
    auto fixture = Fixture {};
    fixture.wall.setNow(std::chrono::system_clock::time_point { 1'700'000'000'999ms });
    CHECK(fixture.clock.now() == natives::dateTimeFromEpoch(1'700'000'000));
}

TEST_CASE("natives.Clock.millisecondsSince")
{
    auto fixture = Fixture {};
    auto const start = fixture.clock.mark();
    fixture.steady.advance(1'999us);
    CHECK(fixture.clock.millisecondsSince(start) == 1);
}

TEST_CASE("natives.Clock.sleep")
{
    auto fixture = Fixture {};
    auto const start = fixture.clock.mark();
    auto const goOn = [] {
        return false;
    };

    CHECK(fixture.clock.sleep(0, goOn) == WaitEnd::Elapsed);
    CHECK(fixture.clock.sleep(-5, goOn) == WaitEnd::Elapsed);
    CHECK(fixture.clock.millisecondsSince(start) == 0);

    CHECK(fixture.clock.sleep(120, goOn) == WaitEnd::Elapsed);
    CHECK(fixture.clock.millisecondsSince(start) == 120);

    auto questions = 0;
    auto const stopAtThird = [&] {
        return ++questions == 3;
    };
    CHECK(fixture.clock.sleep(std::numeric_limits<int64_t>::max(), stopAtThird) == WaitEnd::Stopped);
    CHECK(questions == 3);
}

TEST_CASE("natives.Clock.random")
{
    auto random = natives::RandomNumbers { core::systemRandom() };
    auto seen = std::set<int64_t> {};
    for ([[maybe_unused]] auto const round: std::views::iota(0, 200))
        seen.insert(random.between(2, -1));
    CHECK(seen == std::set<int64_t> { -1, 0, 1, 2 });
    CHECK(random.between(7, 7) == 7);
}
