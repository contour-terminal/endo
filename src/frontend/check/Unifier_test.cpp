// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <ranges>
#include <string>
#include <vector>

#include <frontend/check/ProcessorTime_testing.hpp>
#include <frontend/check/Unifier.hpp>

using namespace endo::frontend;
using endo::typedtree::Primitive;

namespace
{

/// So deep that a function that calls itself for each level would need too much of the stack.
constexpr auto Deep = std::size_t { 200'000 };

struct Fixture
{
    Unifier types { [](TypeName const&, TypeLimit) { return true; } };

    [[nodiscard]] std::string text(TermId id) const { return TermWriter { types }(id); }

    [[nodiscard]] TermId list(TermId element) { return types.make(TermKind::List, { element }); }

    /// @return A type of `levels` pairs, each with two times the one below.
    [[nodiscard]] TermId pairs(TermId inner, std::size_t levels)
    {
        for ([[maybe_unused]] auto const level: std::views::iota(std::size_t { 0 }, levels))
            inner = types.make(TermKind::Tuple, { inner, inner });
        return inner;
    }

    [[nodiscard]] TermId lists(TermId inner, std::size_t levels)
    {
        for ([[maybe_unused]] auto const level: std::views::iota(std::size_t { 0 }, levels))
            inner = list(inner);
        return inner;
    }
};

} // namespace

TEST_CASE_METHOD(Fixture, "Unifier: limits are joined when variables become equal")
{
    auto const one = types.variable(1, 0, { TypeLimit::Comparable });
    auto const other = types.variable(1, 0, { TypeLimit::FunctionFree });
    REQUIRE(types.unify(one, other));
    CHECK(types.state(one).limits == LimitSet { TypeLimit::Comparable, TypeLimit::FunctionFree });

    auto const function = types.function(types.primitive(Primitive::I64), types.primitive(Primitive::I64));
    auto const result = types.unify(other, function);
    REQUIRE_FALSE(result);
    CHECK(result.error().kind == UnifyError::Kind::Limit);
    CHECK(types.kind(one) == TermKind::Variable);
}

TEST_CASE_METHOD(Fixture, "Unifier: number types are joined when variables become equal")
{
    auto const whole = types.variable(1, WholeNumbers);
    auto const fixed = types.variable(1, FixedIntegers);
    REQUIRE(types.unify(whole, fixed));
    CHECK_FALSE(types.unify(whole, types.primitive(Primitive::BigInt)));
    CHECK_FALSE(types.unify(whole, types.variable(1, Fractions)));
    CHECK_FALSE(types.unify(whole, types.rigid(1, "a")));
    CHECK(types.unify(fixed, types.primitive(Primitive::U8)));
    CHECK(text(whole) == "u8");
}

TEST_CASE_METHOD(Fixture, "Unifier: nothing changes if two types cannot be equal")
{
    auto const variable = types.variable(1);
    auto const left = types.make(TermKind::Tuple, { variable, variable });
    auto const right =
        types.make(TermKind::Tuple, { types.primitive(Primitive::I64), types.primitive(Primitive::Str) });
    CHECK_FALSE(types.unify(left, right));
    CHECK(types.kind(variable) == TermKind::Variable);
}

TEST_CASE_METHOD(Fixture, "Unifier: functions that do other things with their argument have other types")
{
    using endo::typedtree::Passing;
    auto const number = types.primitive(Primitive::I64);
    auto const looks = types.function(number, number);
    auto const takes = types.function(number, number, Passing::Take);
    CHECK(text(takes) == "own i64 -> i64");
    CHECK(text(types.function(looks, number, Passing::Change)) == "mut (i64 -> i64) -> i64");
    CHECK_FALSE(types.unify(looks, takes));
    CHECK_FALSE(types.unify(list(takes), list(types.function(number, number, Passing::Change))));

    // A variable that becomes such a function keeps what it does, also in a copy.
    auto const variable = types.variable(1);
    REQUIRE(types.unify(variable, takes));
    CHECK(types.passingOf(variable) == Passing::Take);
    auto const open = types.variable(Unifier::GenericLevel);
    auto const scheme =
        InferredScheme { .type = types.function(open, number, Passing::Take), .variables = { open } };
    CHECK(types.passingOf(types.instantiate(scheme, 1).type) == Passing::Take);
}

TEST_CASE_METHOD(Fixture, "Unifier: what an outer variable becomes is not generic")
{
    auto const outer = types.variable(1);
    auto const bound = types.variable(2);
    REQUIRE(types.unify(outer, list(bound)));
    CHECK(types.state(bound).level == 1);

    auto const older = types.variable(2);
    REQUIRE(types.unify(older, types.variable(1)));
    CHECK(types.state(older).level == 1);
    CHECK(types.generalise(older, 1).variables.empty());
}

TEST_CASE_METHOD(Fixture, "Unifier: the way through many equal variables is short")
{
    // Each variable becomes equal to the next one, in both orders, and then all are looked at. That takes
    // well below a second. With a way as long as the list it would be minutes.
    constexpr auto Deadline = 20.0;
    auto const time = testing::ProcessorTime {};
    auto const isInTime = [&] {
        return time.seconds() < Deadline;
    };
    for (auto const isNewFirst: { false, true })
    {
        auto const variables = std::views::iota(std::size_t { 0 }, Deep)
                               | std::views::transform([&](std::size_t) { return types.variable(1); })
                               | std::ranges::to<std::vector>();
        auto const areJoined = std::ranges::all_of(
            std::views::iota(std::size_t { 1 }, Deep) | std::views::reverse, [&](std::size_t index) {
                auto const one = variables[isNewFirst ? index : index - 1];
                auto const other = variables[isNewFirst ? index - 1 : index];
                return types.unify(one, other).has_value() && isInTime();
            });
        CHECK(areJoined);
        auto const all = types.resolve(variables.front());
        CHECK(std::ranges::all_of(variables,
                                  [&](TermId id) { return types.resolve(id) == all && isInTime(); }));
    }
}

TEST_CASE_METHOD(Fixture, "Unifier: equal parts of a generic type are there once")
{
    constexpr auto Count = std::size_t { 3000 };
    auto const variable = types.variable(1);
    auto parts = std::vector<TermId> {};
    for ([[maybe_unused]] auto const index: std::views::iota(std::size_t { 0 }, Count))
        parts.push_back(types.make(TermKind::Option, { list(variable) }));
    auto const generic = types.generalise(types.make(TermKind::Tuple, std::move(parts)), 0);
    auto const copy = types.instantiate(generic, 1);
    CHECK(types.parts(copy.type).size() == Count);
    CHECK(types.partsFirst(copy.type).size() == 4);
}

TEST_CASE_METHOD(Fixture, "Unifier: a type cannot contain itself")
{
    auto const variable = types.variable(1);
    auto const result = types.unify(variable, list(variable));
    REQUIRE_FALSE(result);
    CHECK(result.error().kind == UnifyError::Kind::Infinite);
}

TEST_CASE_METHOD(Fixture, "Unifier: a named type variable does not leave its definition")
{
    CHECK_FALSE(types.unify(types.variable(1), list(types.rigid(2, "a"))));
    CHECK(types.unify(types.variable(2), list(types.rigid(2, "a"))));
}

TEST_CASE_METHOD(Fixture, "Unifier: the type of an error is equal to every type")
{
    auto const variable = types.variable(1);
    CHECK(types.unify(types.any(), list(variable)));
    CHECK(types.kind(variable) == TermKind::Any);
}

TEST_CASE_METHOD(Fixture, "Unifier: a type that doubles many times takes little time")
{
    constexpr auto Levels = std::size_t { 2000 };
    auto const variable = types.variable(1);
    auto const open = pairs(variable, Levels);
    REQUIRE(types.unify(open, pairs(types.variable(1), Levels)));
    CHECK(types.isTooLarge(open));
    auto const generic = types.generalise(open, 0);
    CHECK(generic.variables.size() == 1);
    auto const copy = types.instantiate(generic, 1);
    REQUIRE(types.unify(copy.type, pairs(types.primitive(Primitive::I64), Levels)));
    CHECK(text(copy.type).size() < 1000);
    CHECK(types.limit(copy.type, TypeLimit::Comparable));
}

TEST_CASE_METHOD(Fixture, "Unifier: a deep type needs no deep stack")
{
    auto const open = lists(types.variable(1), Deep);
    REQUIRE(types.unify(open, lists(types.primitive(Primitive::I64), Deep)));
    CHECK(types.isTooLarge(open));
    CHECK(types.partsFirst(open).size() == Deep + 1);
}
