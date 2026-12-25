// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <algorithm>
#include <cstdint>
#include <random>
#include <ranges>
#include <set>
#include <string>
#include <vector>

#include <frontend/check/LendingPaths.hpp>

using namespace endo::frontend;
using endo::typedtree::LocalId;
using Kind = LendingConflict::Kind;

namespace
{

[[nodiscard]] LentPlace place(uint32_t name, std::vector<std::string> parts = {})
{
    return { .name = LocalId { name }, .parts = std::move(parts) };
}

[[nodiscard]] SourceRange line(uint32_t number)
{
    return { .line = number, .column = 1, .endLine = number, .endColumn = 2 };
}

} // namespace

TEST_CASE("LendingPaths: places")
{
    CHECK(place(1).overlaps(place(1, { "a" })));
    CHECK(place(1, { "a" }).overlaps(place(1)));
    CHECK_FALSE(place(1).overlaps(place(2)));
    CHECK_FALSE(place(1, { "a" }).overlaps(place(1, { "b" })));
    CHECK(place(1, { "a", LentPlace::Element }).overlaps(place(1, { "a", LentPlace::Element, "b" })));
    CHECK_FALSE(place(1, { "a" }).contains(place(1)));
}

TEST_CASE("LendingPaths: what is handed over is gone")
{
    auto paths = LendingPaths {};
    REQUIRE_FALSE(paths.take(place(1), line(3)));
    auto const again = paths.take(place(1), line(4));
    REQUIRE(again);
    CHECK(*again == LendingConflict { .kind = Kind::Gone, .place = place(1), .earlier = line(3) });
    CHECK(paths.look(place(1, { "a" })));
    CHECK_FALSE(paths.look(place(2)));

    // A part of it: the other ones are still there, but not the whole.
    REQUIRE_FALSE(paths.take(place(2, { "a" }), line(5)));
    CHECK(paths.look(place(2)));
    CHECK_FALSE(paths.look(place(2, { "b" })));
    REQUIRE_FALSE(paths.put(place(2, { "a" })));
    CHECK_FALSE(paths.look(place(2)));

    // A part cannot be put into what is gone, but a new whole can.
    CHECK(paths.put(place(1, { "a" })));
    REQUIRE_FALSE(paths.put(place(1)));
    CHECK_FALSE(paths.look(place(1)));
}

TEST_CASE("LendingPaths: an element that is put does not bring back another one")
{
    auto paths = LendingPaths {};
    REQUIRE_FALSE(paths.take(place(1, { LentPlace::Element }), line(1)));
    CHECK_FALSE(paths.put(place(1, { LentPlace::Element })));
    CHECK(paths.look(place(1)));
}

TEST_CASE("LendingPaths: many look, or one changes")
{
    auto paths = LendingPaths {};
    REQUIRE_FALSE(paths.lend(place(1), LentFor::Looking, line(1)));
    auto const outer = paths.loans();
    CHECK_FALSE(paths.lend(place(1), LentFor::Looking, line(2)));
    CHECK_FALSE(paths.look(place(1)));
    auto const change = paths.lend(place(1, { "a" }), LentFor::Changing, line(3));
    REQUIRE(change);
    CHECK(change->kind == Kind::LentToLook);
    CHECK(paths.take(place(1), line(3)));
    CHECK(paths.put(place(1)));
    paths.end(outer);
    CHECK(paths.take(place(1), line(3)));
    paths.end(0);

    REQUIRE_FALSE(paths.lend(place(1, { "a" }), LentFor::Changing, line(4)));
    CHECK_FALSE(paths.lend(place(1, { "b" }), LentFor::Changing, line(5)));
    auto const look = paths.look(place(1));
    REQUIRE(look);
    CHECK(look->kind == Kind::LentToChange);
    CHECK(look->earlier == line(4));
    paths.end(0);
    CHECK_FALSE(paths.take(place(1), line(6)));
}

TEST_CASE("LendingPaths: where ways meet")
{
    auto one = LendingPaths {};
    auto other = LendingPaths {};
    REQUIRE_FALSE(one.take(place(1), line(1)));
    CHECK(other.join(one));
    CHECK_FALSE(other.join(one));
    CHECK(other.look(place(1)));

    // A way that does not get there counts for nothing, and nothing is wrong on it.
    auto left = LendingPaths {};
    REQUIRE_FALSE(left.take(place(2), line(2)));
    left.leave();
    CHECK_FALSE(left.take(place(2), line(3)));
    CHECK_FALSE(other.join(left));
    CHECK_FALSE(other.look(place(2)));
    CHECK(left.join(other));
    CHECK(left.isReachable());
    CHECK(left.look(place(1)));

    other.forget(LocalId { 1 });
    CHECK_FALSE(other.look(place(1)));
}

TEST_CASE("LendingPaths: random steps agree with a model that keeps each smallest part apart")
{
    // Each name has four smallest parts: a.x, a.y, b.x and b.y.
    auto const places = std::vector { place(1),
                                      place(1, { "a" }),
                                      place(1, { "b" }),
                                      place(1, { "a", "x" }),
                                      place(1, { "a", "y" }),
                                      place(1, { "b", "x" }),
                                      place(1, { "b", "y" }) };
    auto const leavesOf = [&](LentPlace const& whole) {
        auto leaves = std::set<LentPlace> {};
        for (auto const& each: places | std::views::drop(3))
            if (whole.contains(each))
                leaves.insert(each);
        return leaves;
    };
    auto const meets = [](std::set<LentPlace> const& leaves, std::set<LentPlace> const& others) {
        return std::ranges::any_of(leaves, [&](LentPlace const& each) { return others.contains(each); });
    };

    auto const seed = GENERATE(range(uint32_t { 0 }, uint32_t { 200 }));
    CAPTURE(seed);
    auto random = std::mt19937 { seed };
    auto const below = [&](std::size_t limit) {
        return static_cast<std::size_t>(random() % limit);
    };

    struct ModelLoan
    {
        std::set<LentPlace> leaves;
        LentFor use {};
    };

    auto gone = std::set<LentPlace> {};
    auto loans = std::vector<ModelLoan> {};
    auto paths = LendingPaths {};
    for (auto const step: std::views::iota(uint32_t { 1 }, uint32_t { 60 }))
    {
        auto const& chosen = places[below(places.size())];
        auto const leaves = leavesOf(chosen);
        auto const isLent = [&](LentFor use) {
            return std::ranges::any_of(loans, [&](ModelLoan const& loan) {
                return (use == LentFor::Changing || loan.use == LentFor::Changing)
                       && meets(leaves, loan.leaves);
            });
        };
        switch (below(5))
        {
            case 0:
                CHECK(paths.look(chosen).has_value() == (meets(leaves, gone) || isLent(LentFor::Looking)));
                break;
            case 1: {
                auto const use = below(2) == 0 ? LentFor::Looking : LentFor::Changing;
                auto const isWrong = meets(leaves, gone) || isLent(use);
                CHECK(paths.lend(chosen, use, line(step)).has_value() == isWrong);
                if (!isWrong)
                    loans.push_back({ .leaves = leaves, .use = use });
                break;
            }
            case 2: {
                auto const isWrong = meets(leaves, gone) || isLent(LentFor::Changing);
                CHECK(paths.take(chosen, line(step)).has_value() == isWrong);
                if (!isWrong)
                    gone.insert(leaves.begin(), leaves.end());
                break;
            }
            case 3: {
                if (isLent(LentFor::Changing))
                    CHECK(paths.put(chosen).has_value());
                else if (!paths.put(chosen))
                    std::erase_if(gone, [&](LentPlace const& each) { return leaves.contains(each); });
                else
                    // Only what is gone as a part of something larger cannot be put.
                    CHECK(meets(leaves, gone));
                break;
            }
            default: {
                auto const count = below(loans.size() + 1);
                loans.resize(count);
                paths.end(count);
                break;
            }
        }
    }
}
