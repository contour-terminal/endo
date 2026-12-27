// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <optional>
#include <ranges>
#include <stdexcept>
#include <string>
#include <thread>
#include <tuple>
#include <utility>

#include <runtime/Threads.hpp>

using namespace endo::runtime;

namespace
{

/// What a call does, by its argument. Runs on any thread.
using Behaviour =
    std::function<ThreadEnding(std::string const& argument, std::atomic<bool> const& isStopped)>;

class FakeWorker final: public ThreadWorker
{
  public:
    explicit FakeWorker(Behaviour const& behaviour): _behaviour { behaviour } {}

    [[nodiscard]] ThreadEnding call(std::shared_ptr<ThreadFunction const> const& /*function*/,
                                    std::string const& argument,
                                    std::atomic<bool> const& isStopped) override
    {
        return _behaviour(argument, isStopped);
    }

  private:
    Behaviour const& _behaviour;
};

constexpr auto Never = [] {
    return false;
};

[[nodiscard]] Threads::RunHere hereAs(Behaviour const& behaviour)
{
    return [&](auto const& /*function*/, std::string const& argument, std::atomic<bool> const& isStopped) {
        return behaviour(argument, isStopped);
    };
}

[[nodiscard]] Threads::MakeWorker workersAs(Behaviour const& behaviour)
{
    return [&] {
        return std::make_unique<FakeWorker>(behaviour);
    };
}

[[nodiscard]] ThreadEnding failure(int32_t mark)
{
    return { .kind = EndingKind::Failure, .second = mark };
}

/// What a call throws on the thread that waits.
[[nodiscard]] ThrownHere thrown(ThrownFor reason)
{
    return { .cause = std::make_exception_ptr(std::runtime_error { "thrown here" }), .reason = reason };
}

/// Waits until a call is stopped.
[[nodiscard]] ThreadEnding untilStopped(std::atomic<bool> const& isStopped)
{
    while (!isStopped)
        std::this_thread::sleep_for(std::chrono::milliseconds { 1 });
    return { .kind = EndingKind::Cancelled };
}

} // namespace

TEST_CASE("Threads.results_are_in_the_order_of_the_calls")
{
    auto const behaviour = Behaviour { [](std::string const& argument, auto const&) {
        // The first ones take longest.
        std::this_thread::sleep_for(std::chrono::microseconds { 2000 / std::stoi(argument) });
        return ThreadEnding { .result = "r" + argument };
    } };
    for (auto const most: { 0, 1, 7 })
    {
        CAPTURE(most);
        auto threads = Threads { static_cast<std::size_t>(most) };
        threads.provideWorkers(workersAs(behaviour));
        auto const work = threads.begin({});
        for (auto const index: std::views::iota(1, 101))
            threads.give(work, std::to_string(index));
        for (auto const index: std::views::iota(1, 101))
        {
            auto const ending = threads.take(work, hereAs(behaviour), Never);
            REQUIRE(ending.has_value());
            CHECK(ending->result == "r" + std::to_string(index));
        }
        threads.end(work);
        CHECK(threads.count() <= static_cast<std::size_t>(most));
    }
}

TEST_CASE("Threads.without_workers_the_one_who_waits_does_it")
{
    auto const behaviour = Behaviour { [caller = std::this_thread::get_id()](auto const&, auto const&) {
        return ThreadEnding { .result = std::this_thread::get_id() == caller ? "here" : "elsewhere" };
    } };
    auto threads = Threads { 4 };
    SECTION("nobody provides them")
    {
    }
    SECTION("they cannot be made")
    {
        threads.provideWorkers([] { return nullptr; });
    }
    auto const work = threads.begin({});
    for ([[maybe_unused]] auto const index: std::views::iota(0, 20))
        threads.give(work, "x");
    for ([[maybe_unused]] auto const index: std::views::iota(0, 20))
        CHECK(threads.take(work, hereAs(behaviour), Never).value().result == "here");
    threads.end(work);
}

TEST_CASE("Threads.the_first_failure_is_told_at_once_and_stops_the_others")
{
    for (auto const* const failing: { "0", "5", "9" })
        for ([[maybe_unused]] auto const round: std::views::iota(0, 50))
        {
            auto const behaviour =
                Behaviour { [&](std::string const& argument, std::atomic<bool> const& isStopped) {
                    return argument == failing ? failure(7) : untilStopped(isStopped);
                } };
            auto threads = Threads { 9 };
            threads.provideWorkers(workersAs(behaviour));
            auto const work = threads.begin({});
            for (auto const index: std::views::iota(0, 10))
                threads.give(work, std::to_string(index));
            auto const ending = threads.take(work, hereAs(behaviour), Never);
            REQUIRE(ending.has_value());
            CHECK(ending->kind == EndingKind::Failure);
            CHECK(ending->second == 7);
            threads.end(work);
        }
}

TEST_CASE("Threads.a_lock_that_another_call_broke_is_not_the_reason")
{
    auto broken = ThreadEnding { .kind = EndingKind::Failure,
                                 .first = RuntimeModuleNumber,
                                 .second = std::to_underlying(RuntimeCheck::LockBroken) };
    // The one that waits gets what its own call throws.
    auto const throwsHere = GENERATE(true, false);
    auto const hasReason = GENERATE(true, false);
    auto isLockBroken = std::atomic<bool> { false };
    auto const breaks = [&](std::atomic<bool> const& isStopped) {
        isLockBroken = true;
        // It still cleans up while the other one is done already.
        std::ignore = untilStopped(isStopped);
        return hasReason ? failure(7) : ThreadEnding { .kind = EndingKind::Cancelled };
    };
    auto const behaviour = Behaviour { [&](std::string const& argument, std::atomic<bool> const& isStopped) {
        if (argument == "breaks")
            return breaks(isStopped);
        while (!isLockBroken)
            std::this_thread::yield();
        return broken;
    } };
    auto threads = Threads { 2 };
    threads.provideWorkers(workersAs(behaviour));
    auto const work = threads.begin({});
    threads.give(work, "breaks");
    threads.give(work, "meets");
    auto const here = [&](auto const& function, std::string const& argument, auto const& isStopped) {
        auto ending = hereAs(behaviour)(function, argument, isStopped);
        if (throwsHere && argument == "meets")
            throw thrown(ThrownFor::BrokenLock);
        return ending;
    };
    auto ending = std::optional<ThreadEnding> {};
    try
    {
        ending = threads.take(work, here, Never);
    }
    catch (std::runtime_error const&)
    {
        CHECK(throwsHere);
        ending = broken;
    }
    threads.end(work);
    REQUIRE(ending.has_value());
    CHECK(ending->kind == EndingKind::Failure);
    CHECK(ending->second == (hasReason ? 7 : broken.second));
}

TEST_CASE("Threads.who_broke_the_lock_here_has_the_reason")
{
    auto isLockBroken = std::atomic<bool> { false };
    auto const behaviour = Behaviour { [&](auto const&, auto const&) {
        while (!isLockBroken)
            std::this_thread::yield();
        return ThreadEnding { .kind = EndingKind::Failure,
                              .first = RuntimeModuleNumber,
                              .second = std::to_underlying(RuntimeCheck::LockBroken) };
    } };
    auto threads = Threads { 1 };
    auto const work = threads.begin({});
    threads.give(work, "breaks");
    threads.provideWorkers(workersAs(behaviour));
    auto const here = [&](auto const&, auto const&, std::atomic<bool> const& isStopped) -> ThreadEnding {
        // A thread starts for the second one, since the one that waits could run the first.
        threads.give(work, "meets");
        threads.give(work, "meets");
        isLockBroken = true;
        std::ignore = untilStopped(isStopped);
        throw thrown(ThrownFor::Itself);
    };
    CHECK_THROWS_AS(threads.take(work, here, Never), std::runtime_error);
    threads.end(work);
}

TEST_CASE("Threads.who_waits_can_give_up")
{
    auto const running = std::make_shared<std::atomic<int>>(0);
    auto const behaviour = Behaviour { [running](auto const&, std::atomic<bool> const& isStopped) {
        ++*running;
        auto ending = untilStopped(isStopped);
        --*running;
        return ending;
    } };
    auto threads = Threads { 2 };
    threads.provideWorkers(workersAs(behaviour));
    auto const work = threads.begin({});
    // The one that waits must not take one of them.
    threads.give(work, "a");
    threads.give(work, "b");
    threads.give(work, "c");
    auto here = 0;
    auto const ending = threads.take(
        work,
        [&](auto const&, auto const&, auto const&) {
            ++here;
            return ThreadEnding {};
        },
        [] { return true; });
    CHECK((!ending || here > 0));
    threads.end(work);
    CHECK(*running == 0);
}

TEST_CASE("Threads.what_is_thrown_here_goes_to_the_one_who_waits")
{
    auto threads = Threads { 0 };
    auto const work = threads.begin({});
    threads.give(work, "a");
    CHECK_THROWS_AS(
        threads.take(
            work,
            [](auto const&, auto const&, auto const&) -> ThreadEnding { throw thrown(ThrownFor::Itself); },
            Never),
        std::runtime_error);
    threads.end(work);
}

TEST_CASE("Threads.works_in_works_do_not_wait_for_each_other")
{
    auto threads = Threads { 2 };
    auto behaviour = Behaviour {};
    // Each call of the first level makes ten of the second.
    behaviour = [&](std::string const& argument, auto const&) {
        if (argument != "outer")
            return ThreadEnding { .result = argument };
        auto const inner = threads.begin({});
        for ([[maybe_unused]] auto const index: std::views::iota(0, 10))
            threads.give(inner, "i");
        auto all = std::string {};
        for ([[maybe_unused]] auto const index: std::views::iota(0, 10))
            all += threads.take(inner, hereAs(behaviour), Never).value().result;
        threads.end(inner);
        return ThreadEnding { .result = std::move(all) };
    };
    threads.provideWorkers(workersAs(behaviour));
    auto const work = threads.begin({});
    for ([[maybe_unused]] auto const index: std::views::iota(0, 40))
        threads.give(work, "outer");
    for ([[maybe_unused]] auto const index: std::views::iota(0, 40))
        CHECK(threads.take(work, hereAs(behaviour), Never).value().result == "iiiiiiiiii");
    threads.end(work);
}

TEST_CASE("Threads.the_end_stops_what_still_runs")
{
    auto const behaviour =
        Behaviour { [](auto const&, std::atomic<bool> const& isStopped) { return untilStopped(isStopped); } };
    auto threads = std::make_unique<Threads>(3U);
    threads->provideWorkers(workersAs(behaviour));
    auto const work = threads->begin({});
    for ([[maybe_unused]] auto const index: std::views::iota(0, 10))
        threads->give(work, "x");
    threads.reset();
    SUCCEED();
}

TEST_CASE("Threads.a_long_work_keeps_no_results_and_never_has_too_many_calls")
{
    auto running = std::atomic<int> { 0 };
    auto most = std::atomic<int> { 0 };
    auto const behaviour = Behaviour { [&](auto const&, auto const&) {
        auto const now = ++running;
        for (auto seen = most.load(); seen < now && !most.compare_exchange_weak(seen, now);)
        {
        }
        std::this_thread::sleep_for(std::chrono::microseconds { 200 });
        --running;
        return ThreadEnding { .result = "x" };
    } };
    // Without any processor for them, the calls still get their threads.
    auto threads = Threads { 0 };
    auto const here = [](auto const&, auto const&, auto const&) -> ThreadEnding {
        throw std::logic_error { "there are threads" };
    };
    threads.provideWorkers(workersAs(behaviour));
    auto const work = threads.begin({});
    for ([[maybe_unused]] auto const index: std::views::iota(0, 1000))
    {
        REQUIRE(threads.waitForFewer(work, 4, here, Never).value().kind == EndingKind::Returned);
        threads.give(work, "x");
    }
    REQUIRE(threads.waitForFewer(work, 1, here, Never).value().kind == EndingKind::Returned);
    CHECK(running == 0);
    CHECK(most <= 4);
    CHECK(threads.count() <= 4);
    threads.end(work);
}

TEST_CASE("Threads.what_was_handed_over_is_run_once_even_when_all_is_stopped")
{
    for ([[maybe_unused]] auto const round: std::views::iota(0, 200))
    {
        auto seen = std::array<std::atomic<int>, 20> {};
        auto const behaviour =
            Behaviour { [&](std::string const& argument, std::atomic<bool> const& isStopped) {
                auto const index = static_cast<std::size_t>(std::stoi(argument));
                ++seen.at(index);
                if (index == 7)
                    return failure(1);
                return index % 3 == 0 ? untilStopped(isStopped) : ThreadEnding {};
            } };
        auto threads = Threads { 3 };
        threads.provideWorkers(workersAs(behaviour));
        auto const work = threads.begin({});
        auto given = std::size_t { 0 };
        while (given < seen.size()
               && threads.waitForFewer(work, 8, hereAs(behaviour), Never).value().kind
                      == EndingKind::Returned)
            threads.give(work, std::to_string(given++));
        threads.end(work, hereAs(behaviour));
        for (auto const& [index, count]: std::views::zip(std::views::iota(std::size_t { 0 }), seen))
        {
            CAPTURE(index, given);
            CHECK(count == (index < given ? 1 : 0));
        }
    }
}

TEST_CASE("Threads.a_call_of_a_long_work_starts_although_nobody_waits_for_it")
{
    auto calls = std::atomic<int> { 0 };
    auto const behaviour = Behaviour { [&](auto const&, auto const&) {
        ++calls;
        return ThreadEnding {};
    } };
    SECTION("on a thread")
    {
        auto threads = Threads { 1 };
        threads.provideWorkers(workersAs(behaviour));
        auto const work = threads.begin({});
        REQUIRE(threads.waitForFewer(work, 4, hereAs(behaviour), Never).value().kind == EndingKind::Returned);
        threads.give(work, "x");
        // As a server that waits for its next client.
        for (auto tries = 0; calls == 0 && tries < 1000; ++tries)
            std::this_thread::sleep_for(std::chrono::milliseconds { 5 });
        CHECK(calls == 1);
        threads.end(work);
    }
    SECTION("here, before the next one, if there are no threads")
    {
        auto threads = Threads { 1 };
        auto const work = threads.begin({});
        threads.give(work, "x");
        REQUIRE(threads.waitForFewer(work, 4, hereAs(behaviour), Never).value().kind == EndingKind::Returned);
        CHECK(calls == 1);
        threads.end(work);
    }
}
