// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <ranges>
#include <stdexcept>
#include <string>
#include <thread>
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
            [](auto const&, auto const&, auto const&) -> ThreadEnding { throw std::runtime_error { "x" }; },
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
