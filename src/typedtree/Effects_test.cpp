// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <string_view>

#include <typedtree/Effects.hpp>

using namespace endo::typedtree;

namespace
{

constexpr auto Names = std::to_array<std::string_view>({
    "console",
    "fs.read",
    "fs.write",
    "net",
    "process",
    "env",
    "clock",
    "random",
    "state",
    "diverge",
    "gc",
    "threads",
    "shared",
});

} // namespace

TEST_CASE("Effects.names_go_both_ways")
{
    CHECK(std::ranges::equal(EffectInfos, Names, {}, &EffectInfo::name));
    for (auto const& info: EffectInfos)
    {
        INFO(info.name);
        CHECK(effectNamed(info.name) == info.effect);
        CHECK(toString(EffectSet { info.effect }) == info.name);
    }
    for (auto const* const name: { "fs", "none", "", "Console", "fs.reads" })
    {
        INFO(name);
        CHECK_FALSE(effectNamed(name).has_value());
    }
}

TEST_CASE("Effects.process_implies_what_a_program_from_outside_can_do")
{
    auto const implied = withImplied({ Effect::Process });
    auto const others = EffectSet { Effect::State, Effect::Gc, Effect::Threads, Effect::Shared };
    auto all = EffectSet {};
    for (auto const& info: EffectInfos)
    {
        INFO(info.name);
        all = all | EffectSet { info.effect };
        CHECK(implied.contains(info.effect) == !others.contains(info.effect));
    }
    CHECK(withImplied(others | EffectSet { Effect::Process }) == all);
    CHECK(withImplied({ Effect::Net }) == EffectSet { Effect::Net });
    CHECK(withImplied({}).empty());

    CHECK(shortest({ Effect::Process, Effect::Net }) == EffectSet { Effect::Process });
    CHECK(shortest(implied) == EffectSet { Effect::Process });
    CHECK(toString(shortest(all)) == "process, state, gc, threads, shared");
    CHECK(shortest({ Effect::Net, Effect::Env }) == EffectSet { Effect::Env, Effect::Net });
}

TEST_CASE("Effects.they_are_written_in_a_fixed_order")
{
    CHECK(toString(EffectSet { Effect::FsRead, Effect::Console }) == "console, fs.read");
    CHECK(toString(EffectSet {}) == "none");
}

TEST_CASE("Effects.sets")
{
    auto const both = EffectSet { Effect::Net, Effect::Env };
    CHECK(both - EffectSet { Effect::Env, Effect::Clock } == EffectSet { Effect::Net });
    CHECK((both - both).empty());
    CHECK(EffectSet { Effect::Net }.isSubsetOf(both));
    CHECK(both.isSubsetOf(both));
    CHECK(EffectSet {}.isSubsetOf({}));
    CHECK_FALSE(both.isSubsetOf({ Effect::Net }));
}

TEST_CASE("Effects.the_lowest_level_of_a_lock_belongs_to_shared")
{
    auto const none = EffectSet { Effect::Shared };
    auto const ten = EffectSet::locksFrom(10);
    auto const twenty = EffectSet::locksFrom(20);
    CHECK(toString(none) == "shared");
    CHECK(toString(ten | EffectSet { Effect::Console }) == "console, shared 10");
    CHECK((ten | twenty) == ten);
    CHECK((ten | none) == ten);
    // Whoever may take locks from 10 on may take one with 20, but not the other way round.
    CHECK(twenty.isSubsetOf(ten));
    CHECK(none.isSubsetOf(twenty));
    CHECK_FALSE(ten.isSubsetOf(twenty));
    CHECK_FALSE(ten.isSubsetOf(none));
    CHECK((twenty - ten).empty());
    CHECK((ten - twenty) == ten);
    CHECK((ten - none) == ten);
    CHECK((none - ten).empty());
    CHECK((ten - EffectSet {}) == ten);
    CHECK((EffectSet { Effect::Console } - ten) == EffectSet { Effect::Console });
    CHECK_FALSE((ten - EffectSet { Effect::Shared }).lowestLock() == std::nullopt);
    CHECK((ten | EffectSet { Effect::Console }).without(Effect::Shared) == EffectSet { Effect::Console });
    CHECK((ten | EffectSet { Effect::Console }).without(Effect::Console) == ten);
    CHECK((ten | EffectSet { Effect::Console }).only(Effect::Shared) == ten);
    CHECK((ten | EffectSet { Effect::Console }).only(Effect::Console) == EffectSet { Effect::Console });
    CHECK(ten.only(Effect::Net).empty());
    CHECK((EffectSet { Effect::Shared, Effect::Console } - EffectSet { Effect::Shared }).lowestLock()
          == std::nullopt);
}
