// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <functional>
#include <initializer_list>

#include <typedtree/TestTree.hpp>

using namespace endo::typedtree;
using namespace endo::typedtree::test;

namespace
{

/// A pattern for values of some type, and the only error expected; no message means it is valid.
struct PatternCase
{
    std::string rule;                          ///< What is tested.
    std::function<TypeId(TestTree&)> matched;  ///< The type of the value matched.
    std::function<PatternId(TestTree&)> build; ///< Builds the pattern.
    std::string message;                       ///< The error, or empty.
};

TypeId pointType(TestTree& t)
{
    return t.named("", "Point");
}

TypeId i64Of(TestTree& t)
{
    return t.i64;
}

TypeId listOf(TestTree& t)
{
    return t.list(t.i64);
}

TypeId pairOf(TestTree& t)
{
    return t.tuple({ t.i64, t.i64 });
}

/// @return A literal pattern.
PatternId literal(TestTree& t, decltype(LiteralPattern::value) value, TypeId type)
{
    return t.pattern(LiteralPattern { std::move(value) }, type);
}

/// Checks each pattern as the first arm of a match on a parameter.
void checkAll(std::initializer_list<PatternCase> cases)
{
    for (auto const& tested: cases)
    {
        INFO(tested.rule);
        auto t = TestTree {};
        t.tree.addTypeDecl({
            .module = "",
            .name = "Point",
            .definition = RecordDecl { { { .name = "x", .type = t.i64 }, { .name = "y", .type = t.str } } },
        });
        auto const type = tested.matched(t);
        auto const match = t.matchOf(t.local(0, type),
                                     {
                                         { .pattern = tested.build(t), .body = t.integer() },
                                         { .pattern = t.any(type), .body = t.integer() },
                                     },
                                     t.i64);
        t.function("f", { TestTree::param(0, type) }, match);
        CHECK(t.messages() == (tested.message.empty() ? Messages {} : Messages { tested.message }));
    }
}

} // namespace

TEST_CASE("Validator.pattern_types")
{
    checkAll({
        {
            .rule = "a pattern for another type",
            .matched = i64Of,
            .build = [](TestTree& t) { return t.any(t.str); },
            .message = "pattern wildcard has type str, expected i64",
        },
        {
            .rule = "int literal",
            .matched = i64Of,
            .build = [](TestTree& t) { return literal(t, IntExpr { "3" }, t.i64); },
            .message = "",
        },
        {
            .rule = "string literal for a number",
            .matched = i64Of,
            .build = [](TestTree& t) { return literal(t, StringExpr { "3" }, t.i64); },
            .message = "pattern literal has type i64, expected str",
        },
        {
            .rule = "int literal that does not fit",
            .matched = [](TestTree& t) { return t.u8; },
            .build = [](TestTree& t) { return literal(t, IntExpr { "300" }, t.u8); },
            .message = "300 is not a value of u8",
        },
        {
            .rule = "bool literal",
            .matched = [](TestTree& t) { return t.boolean; },
            .build = [](TestTree& t) { return literal(t, BoolExpr { false }, t.boolean); },
            .message = "",
        },
        {
            .rule = "unit literal",
            .matched = [](TestTree& t) { return t.unit; },
            .build = [](TestTree& t) { return literal(t, UnitExpr {}, t.unit); },
            .message = "",
        },
        {
            .rule = "float literal for a string",
            .matched = [](TestTree& t) { return t.str; },
            .build = [](TestTree& t) { return literal(t, FloatExpr { 1 }, t.str); },
            .message = "pattern literal has type str, expected f32 or f64",
        },
        {
            .rule = "tuple",
            .matched = pairOf,
            .build =
                [](TestTree& t) {
                    return t.pattern(TuplePattern {}, pairOf(t), { t.any(t.i64), t.any(t.i64) });
                },
            .message = "",
        },
        {
            .rule = "tuple with another number of elements",
            .matched = pairOf,
            .build =
                [](TestTree& t) {
                    return t.pattern(
                        TuplePattern {}, pairOf(t), { t.any(t.i64), t.any(t.i64), t.any(t.i64) });
                },
            .message = "pattern tuple has 3 children, expected 2",
        },
        {
            .rule = "tuple with another element type",
            .matched = pairOf,
            .build =
                [](TestTree& t) {
                    return t.pattern(TuplePattern {}, pairOf(t), { t.any(t.i64), t.any(t.str) });
                },
            .message = "pattern wildcard has type str, expected i64",
        },
        {
            .rule = "tuple for a number",
            .matched = i64Of,
            .build =
                [](TestTree& t) { return t.pattern(TuplePattern {}, t.i64, { t.any(t.i64), t.any(t.i64) }); },
            .message = "pattern tuple has type i64, expected a tuple",
        },
        {
            .rule = "list",
            .matched = listOf,
            .build =
                [](TestTree& t) {
                    return t.pattern(ListPattern {}, listOf(t), { t.any(t.i64), t.any(t.i64) });
                },
            .message = "",
        },
        {
            .rule = "list with another element type",
            .matched = listOf,
            .build = [](TestTree& t) { return t.pattern(ListPattern {}, listOf(t), { t.any(t.str) }); },
            .message = "pattern wildcard has type str, expected i64",
        },
        {
            .rule = "list for a number",
            .matched = i64Of,
            .build = [](TestTree& t) { return t.pattern(ListPattern {}, t.i64); },
            .message = "pattern list has type i64, expected a list",
        },
        {
            .rule = "cons",
            .matched = listOf,
            .build =
                [](TestTree& t) {
                    return t.pattern(ConsPattern {}, listOf(t), { t.any(t.i64), t.any(listOf(t)) });
                },
            .message = "",
        },
        {
            .rule = "cons whose tail is an element",
            .matched = listOf,
            .build =
                [](TestTree& t) {
                    return t.pattern(ConsPattern {}, listOf(t), { t.any(t.i64), t.any(t.i64) });
                },
            .message = "pattern wildcard has type i64, expected (list i64)",
        },
        {
            .rule = "record",
            .matched = pointType,
            .build =
                [](TestTree& t) {
                    return t.pattern(RecordPattern { { "y" } }, pointType(t), { t.any(t.str) });
                },
            .message = "",
        },
        {
            .rule = "record with an unknown field",
            .matched = pointType,
            .build =
                [](TestTree& t) {
                    return t.pattern(RecordPattern { { "z" } }, pointType(t), { t.any(t.str) });
                },
            .message = "type Point has no field 'z'",
        },
        {
            .rule = "record with a repeated field",
            .matched = pointType,
            .build =
                [](TestTree& t) {
                    return t.pattern(
                        RecordPattern { { "y", "y" } }, pointType(t), { t.any(t.str), t.any(t.str) });
                },
            .message = "field 'y' is named twice",
        },
        {
            .rule = "record with another field type",
            .matched = pointType,
            .build =
                [](TestTree& t) {
                    return t.pattern(RecordPattern { { "y" } }, pointType(t), { t.any(t.i64) });
                },
            .message = "pattern wildcard has type i64, expected str",
        },
        {
            .rule = "record for a number",
            .matched = i64Of,
            .build = [](TestTree& t) { return t.pattern(RecordPattern {}, t.i64); },
            .message = "pattern record has type i64, expected a record",
        },
        {
            .rule = "record with fewer patterns than names",
            .matched = pointType,
            .build =
                [](TestTree& t) {
                    return t.pattern(RecordPattern { { "x", "y" } }, pointType(t), { t.any(t.i64) });
                },
            .message = "pattern record has 1 child, expected 2",
        },
        {
            .rule = "case",
            .matched = [](TestTree& t) { return t.option(t.i64); },
            .build =
                [](TestTree& t) {
                    return t.pattern(CasePattern { "Some" }, t.option(t.i64), { t.any(t.i64) });
                },
            .message = "",
        },
        {
            .rule = "case that the type does not have",
            .matched = [](TestTree& t) { return t.option(t.i64); },
            .build =
                [](TestTree& t) {
                    return t.pattern(CasePattern { "Ok" }, t.option(t.i64), { t.any(t.i64) });
                },
            .message = "type (option i64) has no case 'Ok'",
        },
        {
            .rule = "case with too few fields",
            .matched = [](TestTree& t) { return t.option(t.i64); },
            .build = [](TestTree& t) { return t.pattern(CasePattern { "Some" }, t.option(t.i64)); },
            .message = "pattern case has 0 children, expected 1",
        },
        {
            .rule = "a list matched by the case ::",
            .matched = listOf,
            .build =
                [](TestTree& t) {
                    return t.pattern(CasePattern { "::" }, listOf(t), { t.any(t.i64), t.any(listOf(t)) });
                },
            .message = "type (list i64) has no case '::'",
        },
        {
            .rule = "or with one alternative",
            .matched = i64Of,
            .build = [](TestTree& t) { return t.pattern(OrPattern {}, t.i64, { t.any(t.i64) }); },
            .message = "pattern or has 1 child, expected at least 2",
        },
        {
            .rule = "or with another type",
            .matched = i64Of,
            .build =
                [](TestTree& t) { return t.pattern(OrPattern {}, t.i64, { t.any(t.i64), t.any(t.str) }); },
            .message = "pattern wildcard has type str, expected i64",
        },
        {
            .rule = "as with another type",
            .matched = i64Of,
            .build =
                [](TestTree& t) {
                    return t.pattern(
                        AsPattern { .local = LocalId { 1 }, .name = "p" }, t.i64, { t.any(t.str) });
                },
            .message = "pattern wildcard has type str, expected i64",
        },
    });
}

TEST_CASE("Validator.or_patterns_bind_the_same_locals")
{
    // A pattern for a pair whose elements are given.
    static auto const pair = [](TestTree& t, PatternId first, PatternId second) {
        return t.pattern(TuplePattern {}, pairOf(t), { first, second });
    };
    checkAll({
        {
            .rule = "the same local in another place",
            .matched = pairOf,
            .build =
                [](TestTree& t) {
                    return t.pattern(
                        OrPattern {},
                        pairOf(t),
                        { pair(t, t.bind(1, t.i64), t.any(t.i64)), pair(t, t.any(t.i64), t.bind(1, t.i64)) });
                },
            .message = "",
        },
        {
            .rule = "a local that one alternative misses",
            .matched = pairOf,
            .build =
                [](TestTree& t) {
                    return t.pattern(OrPattern {},
                                     pairOf(t),
                                     {
                                         pair(t, t.bind(1, t.i64), t.bind(2, t.i64)),
                                         pair(t, t.any(t.i64), t.bind(2, t.i64)),
                                     });
                },
            .message = "alternative 2 of or does not bind the same locals as the first",
        },
        {
            .rule = "a local that only a later alternative has",
            .matched = pairOf,
            .build =
                [](TestTree& t) {
                    return t.pattern(OrPattern {}, pairOf(t), { t.any(pairOf(t)), t.bind(1, pairOf(t)) });
                },
            .message = "alternative 2 of or does not bind the same locals as the first",
        },
        {
            .rule = "a local bound twice in one alternative",
            .matched = pairOf,
            .build = [](TestTree& t) { return pair(t, t.bind(1, t.i64), t.bind(1, t.i64)); },
            .message = "local 1 is bound twice",
        },
    });
}

TEST_CASE("Validator.pattern_locals")
{
    auto t = TestTree {};
    auto const some = [&](PatternId content) {
        return t.pattern(CasePattern { "Some" }, t.option(t.i64), { content });
    };
    auto const none = [&] {
        return t.add(CaseExpr { "None" }, t.option(t.i64));
    };
    auto const expect = [&](std::vector<Arm> arms, Messages const& messages) {
        t.inFunction(t.matchOf(none(), std::move(arms), t.i64));
        CHECK(t.messages() == messages);
    };
    SECTION("in the guard and the body")
    {
        auto const guard =
            t.add(CompareExpr { CompareOp::Gt }, t.boolean, { t.local(1, t.i64), t.integer("0") });
        expect({ { .pattern = some(t.bind(1, t.i64)), .guard = guard, .body = t.local(1, t.i64) } }, {});
    }
    SECTION("with another type")
    {
        expect(
            {
                {
                    .pattern = some(t.bind(1, t.i64)),
                    .body = t.block({ t.let(2, t.local(1, t.str)), t.integer() }),
                },
            },
            { "local 1 has type i64, but is used as str" });
    }
    SECTION("in another arm")
    {
        expect(
            {
                { .pattern = some(t.bind(1, t.i64)), .body = t.integer() },
                { .pattern = t.any(t.option(t.i64)), .body = t.local(1, t.i64) },
            },
            { "unknown local 1" });
    }
}
