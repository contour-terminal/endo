// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <functional>
#include <ranges>
#include <string>
#include <thread>
#include <vector>

#include <runtime/Locks.hpp>

using namespace endo::runtime;

namespace
{

constexpr auto Never = [] {
    return false;
};

} // namespace

TEST_CASE("Locks.no_change_of_a_thread_is_lost")
{
    auto locks = Locks {};
    auto const lock = locks.make("0", 0);
    auto threads = std::vector<std::thread> {};
    for ([[maybe_unused]] auto const index: std::views::iota(0, 8))
        threads.emplace_back([&] {
            auto held = HeldLocks {};
            for ([[maybe_unused]] auto const round: std::views::iota(0, 500))
            {
                auto const content = locks.take(lock, held, Never);
                locks.change(lock, held, std::to_string(std::stoi(content.value()) + 1));
            }
        });
    for (auto& thread: threads)
        thread.join();
    auto held = HeldLocks {};
    CHECK(locks.take(lock, held, Never) == "4000");
}

TEST_CASE("Locks.only_a_higher_level_can_be_taken_as_well")
{
    auto locks = Locks {};
    auto const low = locks.make("low", 10);
    auto const same = locks.make("same", 10);
    auto const high = locks.make("high", 20);
    auto held = HeldLocks {};
    REQUIRE(locks.take(low, held, Never) == "low");
    CHECK(locks.take(low, held, Never) == std::unexpected { LockRefusal::WrongOrder });
    CHECK(locks.take(same, held, Never) == std::unexpected { LockRefusal::WrongOrder });
    REQUIRE(locks.take(high, held, Never) == "high");
    CHECK(held.locks.size() == 2);
    locks.leave(high, held);
    locks.leave(low, held);
    CHECK(locks.take(high, held, Never) == "high");
    CHECK(locks.take(low, held, Never) == std::unexpected { LockRefusal::WrongOrder });
}

TEST_CASE("Locks.a_broken_lock_says_so_to_all")
{
    auto locks = Locks {};
    auto const first = locks.make("first", 1);
    auto const second = locks.make("second", 2);
    auto held = HeldLocks {};
    REQUIRE(locks.take(first, held, Never).has_value());
    REQUIRE(locks.take(second, held, Never).has_value());
    // One that waits learns it, too.
    auto told = LockRefusal::Stopped;
    auto waiting = std::thread { [&] {
        auto own = HeldLocks {};
        if (auto const content = locks.take(second, own, Never); !content)
            told = content.error();
    } };
    locks.breakFrom(held, 1);
    waiting.join();
    CHECK(told == LockRefusal::Broken);
    CHECK(held.locks.size() == 1);
    locks.leave(first, held);
    CHECK(locks.take(first, held, Never) == "first");
}

TEST_CASE("Locks.who_waits_can_give_up")
{
    auto locks = Locks {};
    auto const lock = locks.make("x", 0);
    auto held = HeldLocks {};
    REQUIRE(locks.take(lock, held, Never).has_value());
    auto other = HeldLocks {};
    CHECK(locks.take(lock, other, [] { return true; }) == std::unexpected { LockRefusal::Stopped });
    CHECK(other.locks.empty());
}
