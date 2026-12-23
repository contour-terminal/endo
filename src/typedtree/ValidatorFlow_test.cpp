// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_container_properties.hpp>

#include <functional>
#include <initializer_list>
#include <string>

#include <typedtree/TestTree.hpp>

using namespace endo::typedtree;
using namespace endo::typedtree::test;

namespace
{

/// Checks that each body gives exactly the one error it names, or none if the message is empty.
void checkAll(std::initializer_list<BrokenBody> cases)
{
    for (auto const& tested: cases)
    {
        INFO(tested.rule);
        auto t = TestTree {};
        t.inFunction(tested.build(t));
        CHECK(t.messages() == (tested.message.empty() ? Messages {} : Messages { tested.message }));
    }
}

ExprId leave(TestTree& t, std::optional<TryId> target, TypeId type)
{
    return t.add(ExitWithExpr { target }, type, { t.add(CaseExpr { "None" }, t.option(t.i64)) });
}

/// @return A tryWith with number 1 for `option<i64>`, whose only handler matches anything.
ExprId attempt(TestTree& t, ExprId body, ExprId handler)
{
    return t.add(
        TryWithExpr {
            .number = TryId { 1 },
            .catches = t.option(t.i64),
            .arms = { { .pattern = t.any(t.option(t.i64)), .body = handler } },
        },
        t.tree.expr(body).type,
        { body });
}

ExprId finallyOf(TestTree& t, ExprId body, ExprId last)
{
    return t.add(TryFinallyExpr {}, t.tree.expr(body).type, { body, last });
}

ExprId loop(TestTree& t, ExprId body)
{
    return t.add(WhileExpr {}, t.unit, { t.flag(), body });
}

ExprId letMutable(TestTree& t, uint32_t number, ExprId value)
{
    return t.add(LetExpr { .local = LocalId { number }, .name = "m", .isMutable = true }, t.unit, { value });
}

ExprId assign(TestTree& t, uint32_t number, ExprId value)
{
    return t.add(AssignExpr { LocalRef { LocalId { number } } }, t.unit, { value });
}

ExprId lazyOf(TestTree& t, ExprId body, std::vector<LocalId> captures = {})
{
    return t.add(LazyExpr { std::move(captures) }, t.lazy(t.tree.expr(body).type), { body });
}

ExprId seqOf(TestTree& t, ExprId body, std::vector<LocalId> captures = {})
{
    return t.add(SeqExpr { std::move(captures) }, t.seq(t.i64), { body });
}

} // namespace

// {{{ locals

TEST_CASE("Validator.scopes")
{
    checkAll({
        { .rule = "a parameter", .build = [](TestTree& t) { return t.local(0, t.i64); }, .message = "" },
        {
            .rule = "a local that nothing binds",
            .build = [](TestTree& t) { return t.local(5, t.i64); },
            .message = "unknown local 5",
        },
        {
            .rule = "a local after its block",
            .build =
                [](TestTree& t) {
                    return t.block({
                        t.block({ t.let(1, t.integer()), t.nothing() }),
                        t.let(2, t.local(1, t.i64)),
                        t.nothing(),
                    });
                },
            .message = "unknown local 1",
        },
        {
            .rule = "a local before its let",
            .build =
                [](TestTree& t) {
                    return t.block({ t.let(1, t.local(2, t.i64)), t.let(2, t.integer()), t.nothing() });
                },
            .message = "unknown local 2",
        },
        {
            .rule = "a local in its own value",
            .build = [](TestTree& t) { return t.block({ t.let(1, t.local(1, t.i64)), t.nothing() }); },
            .message = "unknown local 1",
        },
        {
            .rule = "a loop variable after the loop",
            .build =
                [](TestTree& t) {
                    return t.block({
                        t.add(ForListExpr { .local = LocalId { 1 }, .name = "x" },
                              t.unit,
                              { t.add(ListExpr {}, t.list(t.i64)), t.nothing() }),
                        t.local(1, t.i64),
                    });
                },
            .message = "unknown local 1",
        },
        {
            .rule = "a loop variable with another type",
            .build =
                [](TestTree& t) {
                    return t.add(ForListExpr { .local = LocalId { 1 }, .name = "x" },
                                 t.unit,
                                 {
                                     t.add(ListExpr {}, t.list(t.str)),
                                     t.block({ t.let(2, t.local(1, t.i64)), t.nothing() }),
                                 });
                },
            .message = "local 1 has type str, but is used as i64",
        },
        {
            .rule = "the variable of a range",
            .build =
                [](TestTree& t) {
                    auto const small = [&] {
                        return t.add(IntExpr { "1" }, t.u8);
                    };
                    return t.add(
                        ForRangeExpr { .local = LocalId { 1 }, .name = "i" },
                        t.unit,
                        { small(), small(), small(), t.block({ t.let(2, t.local(1, t.i64)), t.nothing() }) });
                },
            .message = "local 1 has type u8, but is used as i64",
        },
        {
            .rule = "a number bound twice",
            .build =
                [](TestTree& t) {
                    return t.block({ t.let(1, t.integer()), t.let(1, t.integer()), t.nothing() });
                },
            .message = "local 1 is bound twice",
        },
        {
            .rule = "a number bound again in a lambda",
            .build = [](TestTree& t) { return t.lambda({ TestTree::param(0, t.i64) }, t.integer()); },
            .message = "local 0 is bound twice",
        },
        {
            .rule = "let outside a block",
            .build = [](TestTree& t) { return loop(t, t.let(1, t.integer())); },
            .message = "let stands outside a block",
        },
        {
            .rule = "letRec outside a block",
            .build =
                [](TestTree& t) {
                    return loop(t,
                                t.add(LetRecExpr { { { .local = LocalId { 1 }, .name = "r" } } },
                                      t.unit,
                                      { t.lambda({ TestTree::param(2, t.i64) }, t.integer()) }));
                },
            .message = "letRec stands outside a block",
        },
        {
            .rule = "letRec with something else than a lambda",
            .build =
                [](TestTree& t) {
                    return t.block({
                        t.add(LetRecExpr { { { .local = LocalId { 1 }, .name = "r" } } },
                              t.unit,
                              { t.integer() }),
                        t.nothing(),
                    });
                },
            .message = "child 1 of letRec is not a lambda",
        },
    });
}

TEST_CASE("Validator.a_function_and_main_number_their_locals_apart")
{
    auto t = TestTree {};
    t.function("a", { TestTree::param(0, t.i64) }, t.integer());
    t.function("b", { TestTree::param(0, t.str) }, t.local(0, t.str));
    t.main({ t.block({ t.let(0, t.integer()), t.nothing() }) });
    CHECK_THAT(t.messages(), Catch::Matchers::IsEmpty());
}

TEST_CASE("Validator.assignments")
{
    checkAll({
        {
            .rule = "to a mutable local",
            .build =
                [](TestTree& t) {
                    return t.block({ letMutable(t, 1, t.integer()), assign(t, 1, t.integer()) });
                },
            .message = "",
        },
        {
            .rule = "to an immutable local",
            .build = [](TestTree& t) { return assign(t, 0, t.integer()); },
            .message = "local 0 is not mutable",
        },
        {
            .rule = "of another type",
            .build =
                [](TestTree& t) {
                    return t.block({ letMutable(t, 1, t.integer()), assign(t, 1, t.text()) });
                },
            .message = "child 1 of assign has type str, expected i64",
        },
        {
            .rule = "to a local that does not exist",
            .build = [](TestTree& t) { return assign(t, 4, t.integer()); },
            .message = "unknown local 4",
        },
    });

    auto t = TestTree {};
    auto const a = t.value("a", t.i64);
    t.main({ t.init(a, t.integer()), t.add(AssignExpr { TopLevelRef { a } }, t.unit, { t.integer() }) });
    CHECK(t.messages() == Messages { "'a' is not mutable" });
}

TEST_CASE("Validator.lambda_types")
{
    auto t = TestTree {};
    auto const add = [&](std::vector<Param> params, ExprId body, TypeId type) {
        t.inFunction(t.add(
            LambdaExpr { .params = std::move(params), .captures = {}, .notChecked = {} }, type, { body }));
        return t.messages();
    };
    SECTION("no parameters")
    {
        CHECK(add({}, t.integer(), t.i64) == Messages { "lambda has no parameters" });
    }
    SECTION("a type without parameters")
    {
        CHECK(add({ TestTree::param(1, t.i64) }, t.integer(), t.i64)
              == Messages { "lambda has type i64, which does not take 1 argument" });
    }
    SECTION("a parameter of another type")
    {
        CHECK(add({ TestTree::param(1, t.str) }, t.integer(), t.fun({ t.i64 }, t.i64))
              == Messages { "parameter 1 of lambda has type str, expected i64" });
    }
    SECTION("a body of another type")
    {
        CHECK(add({ TestTree::param(1, t.i64) }, t.text(), t.fun({ t.i64 }, t.i64))
              == Messages { "child 1 of lambda has type str, expected i64" });
    }
}

TEST_CASE("Validator.captures")
{
    static auto const x = LocalId { 0 };
    checkAll({
        {
            .rule = "listed",
            .build =
                [](TestTree& t) { return t.lambda({ TestTree::param(1, t.i64) }, t.local(0, t.i64), { x }); },
            .message = "",
        },
        {
            .rule = "missing in a lambda",
            .build = [](TestTree& t) { return t.lambda({ TestTree::param(1, t.i64) }, t.local(0, t.i64)); },
            .message = "local 0 is not captured",
        },
        {
            .rule = "missing in a lazy",
            .build = [](TestTree& t) { return lazyOf(t, t.local(0, t.i64)); },
            .message = "local 0 is not captured",
        },
        {
            .rule = "missing in a seq",
            .build = [](TestTree& t) { return seqOf(t, t.add(YieldExpr {}, t.unit, { t.local(0, t.i64) })); },
            .message = "local 0 is not captured",
        },
        {
            .rule = "listed in a seq",
            .build =
                [](TestTree& t) {
                    return seqOf(t, t.add(YieldExpr {}, t.unit, { t.local(0, t.i64) }), { x });
                },
            .message = "",
        },
        {
            .rule = "used only by a lambda inside",
            .build =
                [](TestTree& t) {
                    return t.lambda({ TestTree::param(1, t.i64) },
                                    t.lambda({ TestTree::param(2, t.i64) }, t.local(0, t.i64), { x }),
                                    { x });
                },
            .message = "",
        },
        {
            .rule = "used only by a lambda inside, and missing",
            .build =
                [](TestTree& t) {
                    return t.lambda({ TestTree::param(1, t.i64) },
                                    t.lambda({ TestTree::param(2, t.i64) }, t.local(0, t.i64), { x }));
                },
            .message = "local 0 is not captured",
        },
        {
            .rule = "listed but not used",
            .build = [](TestTree& t) { return t.lambda({ TestTree::param(1, t.i64) }, t.integer(), { x }); },
            .message = "local 0 is captured but not used",
        },
        {
            .rule = "a local after its block",
            .build =
                [](TestTree& t) {
                    return t.block({
                        t.block({ t.let(1, t.integer()), t.nothing() }),
                        t.let(2, lazyOf(t, t.integer(), { LocalId { 1 } })),
                        t.integer(),
                    });
                },
            .message = "unknown local 1",
        },
        {
            .rule = "a mutable local in a seq",
            .build =
                [](TestTree& t) {
                    auto const body = t.block({ t.let(2, t.local(1, t.i64)), t.nothing() });
                    return t.block({ letMutable(t, 1, t.integer()), seqOf(t, body, { LocalId { 1 } }) });
                },
            .message = "local 1 is mutable and cannot be captured",
        },
        {
            .rule = "a mutable local in a lazy",
            .build =
                [](TestTree& t) {
                    return t.block(
                        { letMutable(t, 1, t.integer()), lazyOf(t, t.local(1, t.i64), { LocalId { 1 } }) });
                },
            .message = "local 1 is mutable and cannot be captured",
        },
        {
            .rule = "listed twice",
            .build =
                [](TestTree& t) {
                    return t.lambda({ TestTree::param(1, t.i64) }, t.local(0, t.i64), { x, x });
                },
            .message = "local 0 is captured twice",
        },
        {
            .rule = "a parameter of the lambda itself",
            .build =
                [](TestTree& t) {
                    return t.lambda({ TestTree::param(1, t.i64) }, t.local(1, t.i64), { LocalId { 1 } });
                },
            .message = "unknown local 1",
        },
        {
            .rule = "a mutable local",
            .build =
                [](TestTree& t) {
                    return t.block(
                        { letMutable(t, 1, t.integer()), lazyOf(t, t.local(1, t.i64), { LocalId { 1 } }) });
                },
            .message = "local 1 is mutable and cannot be captured",
        },
    });
}

TEST_CASE("Validator.letRec_captures")
{
    auto t = TestTree {};
    auto const type = t.fun({ t.i64 }, t.i64);
    auto const even = LocalId { 1 };
    auto const odd = LocalId { 2 };
    // Two lambdas that call each other; the argument is what the second one captures.
    auto const build = [&](std::vector<LocalId> captures) {
        auto const callOf = [&](LocalId callee, uint32_t argument) {
            return t.add(CallIndirectExpr { CallPosition::Tail },
                         t.i64,
                         { t.add(LocalExpr { callee }, type), t.local(argument, t.i64) });
        };
        t.inFunction(t.block({
            t.add(LetRecExpr { { { .local = even, .name = "even" }, { .local = odd, .name = "odd" } } },
                  t.unit,
                  {
                      t.lambda({ TestTree::param(3, t.i64) }, callOf(odd, 3), { odd }),
                      t.lambda({ TestTree::param(4, t.i64) }, callOf(even, 4), std::move(captures)),
                  }),
            callOf(even, 0),
        }));
        return t.messages();
    };
    SECTION("complete")
    {
        CHECK_THAT(build({ even }), Catch::Matchers::IsEmpty());
    }
    SECTION("missing")
    {
        CHECK(build({}) == Messages { "local 1 is not captured" });
    }
}

// }}}
// {{{ cleanup

TEST_CASE("Validator.cleanup_of_blocks")
{
    auto t = TestTree {};
    auto const file = t.file();
    auto const close = Target { BuiltinRef { "close" } };
    auto const openAs = [&](uint32_t number) {
        return t.let(number, t.open());
    };
    auto const first = LocalId { 1 };
    auto const second = LocalId { 2 };
    auto const expect = [&](ExprId body, Messages const& messages) {
        t.inFunction(body);
        CHECK(t.messages() == messages);
    };

    SECTION("valid")
    {
        expect(t.block({ openAs(1), openAs(2), t.integer() },
                       { { .local = first, .close = close }, { .local = second, .close = close } }),
               {});
    }
    SECTION("another order")
    {
        expect(t.block({ openAs(1), openAs(2), t.integer() },
                       { { .local = second, .close = close }, { .local = first, .close = close } }),
               { "the cleanup of block is not in the order of binding" });
    }
    SECTION("a parameter of the function")
    {
        expect(t.block({ t.integer() }, { { .local = LocalId { 0 }, .close = close } }),
               { "block closes local 0, which it does not bind" });
    }
    SECTION("a local of a block inside")
    {
        expect(t.block({ t.block({ openAs(1), t.nothing() }), t.integer() },
                       { { .local = first, .close = close } }),
               { "block closes local 1, which it does not bind" });
    }
    SECTION("a local bound by the pattern of its arm")
    {
        auto const arm = Arm {
            .pattern = t.bind(1, file),
            .body = t.block({ t.integer() }, { { .local = first, .close = close } }),
        };
        expect(t.matchOf(t.open(), { arm }, t.i64), {});
    }
    SECTION("a local bound by the pattern of an arm further out")
    {
        auto const inner = t.block({ t.integer() }, { { .local = first, .close = close } });
        auto const arm = Arm { .pattern = t.bind(1, file), .body = t.block({ t.nothing(), inner }) };
        expect(t.matchOf(t.open(), { arm }, t.i64), { "block closes local 1, which it does not bind" });
    }
    SECTION("the same local twice")
    {
        t.inFunction(t.block({ t.let(1, t.open()), t.integer() },
                             { { .local = first, .close = close }, { .local = first, .close = close } }));
        CHECK(t.messages() == Messages { "the cleanup of block is not in the order of binding" });
    }
    SECTION("a local that does not exist")
    {
        t.inFunction(t.block({ t.integer() }, { { .local = LocalId { 9 }, .close = close } }));
        CHECK(t.messages() == Messages { "block closes local 9, which it does not bind" });
    }
    SECTION("another function than the type names")
    {
        expect(t.block({ openAs(1), t.integer() }, { { .local = first, .close = BuiltinRef { "open" } } }),
               { "'open' is not the closing function of File" });
    }
    SECTION("a value that cannot be closed")
    {
        expect(t.block({ t.let(1, t.integer()), t.integer() }, { { .local = first, .close = close } }),
               { "'close' is not the closing function of i64" });
    }
}

// }}}
// {{{ early exits

TEST_CASE("Validator.break_and_continue")
{
    checkAll({
        {
            .rule = "in a loop",
            .build = [](TestTree& t) { return loop(t, t.add(ContinueExpr {}, t.unit)); },
            .message = "",
        },
        {
            .rule = "break outside",
            .build = [](TestTree& t) { return t.add(BreakExpr {}, t.unit); },
            .message = "break stands outside a loop",
        },
        {
            .rule = "continue outside",
            .build = [](TestTree& t) { return t.add(ContinueExpr {}, t.unit); },
            .message = "continue stands outside a loop",
        },
        {
            .rule = "through a cleanup",
            .build =
                [](TestTree& t) { return loop(t, finallyOf(t, t.add(BreakExpr {}, t.unit), t.nothing())); },
            .message = "",
        },
        {
            .rule = "out of a lambda",
            .build =
                [](TestTree& t) {
                    auto const lambda = t.lambda({ TestTree::param(1, t.i64) }, t.add(BreakExpr {}, t.unit));
                    return loop(t, t.block({ t.let(2, lambda), t.nothing() }));
                },
            .message = "break stands outside a loop",
        },
        {
            .rule = "out of a lazy",
            .build =
                [](TestTree& t) {
                    return loop(t,
                                t.block({ t.let(2, lazyOf(t, t.add(BreakExpr {}, t.unit))), t.nothing() }));
                },
            .message = "break stands outside a loop",
        },
        {
            .rule = "out of a seq",
            .build =
                [](TestTree& t) {
                    return loop(t, t.block({ t.let(2, seqOf(t, t.add(BreakExpr {}, t.unit))), t.nothing() }));
                },
            .message = "break stands outside a loop",
        },
        {
            .rule = "out of a finally",
            .build =
                [](TestTree& t) { return loop(t, finallyOf(t, t.nothing(), t.add(BreakExpr {}, t.unit))); },
            .message = "break stands outside a loop",
        },
        {
            .rule = "inside a finally",
            .build =
                [](TestTree& t) { return finallyOf(t, t.nothing(), loop(t, t.add(BreakExpr {}, t.unit))); },
            .message = "",
        },
        {
            .rule = "in the list that a loop goes over",
            .build =
                [](TestTree& t) {
                    return t.add(ForListExpr { .local = LocalId { 1 }, .name = "x" },
                                 t.unit,
                                 { t.add(BreakExpr {}, t.list(t.i64)), t.nothing() });
                },
            .message = "break stands outside a loop",
        },
    });
}

TEST_CASE("Validator.exitWith")
{
    checkAll({
        {
            .rule = "to its tryWith",
            .build = [](TestTree& t) { return attempt(t, leave(t, TryId { 1 }, t.i64), t.integer()); },
            .message = "",
        },
        {
            .rule = "to a tryWith that does not exist",
            .build = [](TestTree& t) { return leave(t, TryId { 3 }, t.i64); },
            .message = "unknown target (try 3)",
        },
        {
            .rule = "from a handler to its own tryWith",
            .build = [](TestTree& t) { return attempt(t, t.integer(), leave(t, TryId { 1 }, t.i64)); },
            .message = "unknown target (try 1)",
        },
        {
            .rule = "with another type than the tryWith catches",
            .build =
                [](TestTree& t) {
                    auto const value = t.add(CaseExpr { "None" }, t.option(t.str));
                    return attempt(t, t.add(ExitWithExpr { TryId { 1 } }, t.i64, { value }), t.integer());
                },
            .message = "child 1 of exitWith has type (option str), expected (option i64)",
        },
        {
            .rule = "from the function",
            .build = [](TestTree& t) { return leave(t, {}, t.option(t.i64)); },
            .message = "",
        },
        {
            .rule = "from the function with another type",
            .build = [](TestTree& t) { return leave(t, {}, t.option(t.str)); },
            .message = "child 1 of exitWith has type (option i64), expected (option str)",
        },
        {
            .rule = "with a Some",
            .build =
                [](TestTree& t) {
                    auto const value = t.add(CaseExpr { "Some" }, t.option(t.i64), { t.integer() });
                    return t.add(ExitWithExpr {}, t.option(t.i64), { value });
                },
            .message = "exitWith leaves with a 'Some'",
        },
        {
            .rule = "with an Ok",
            .build =
                [](TestTree& t) {
                    auto const type = t.result(t.i64, t.str);
                    return t.add(ExitWithExpr {}, type, { t.add(CaseExpr { "Ok" }, type, { t.integer() }) });
                },
            .message = "exitWith leaves with a 'Ok'",
        },
        {
            .rule = "with a number",
            .build = [](TestTree& t) { return t.add(ExitWithExpr {}, t.i64, { t.integer() }); },
            .message = "child 1 of exitWith has type i64, expected an option or a result",
        },
        {
            .rule = "out of a lambda to a tryWith",
            .build =
                [](TestTree& t) {
                    auto const lambda = t.lambda({ TestTree::param(1, t.i64) }, leave(t, TryId { 1 }, t.i64));
                    return attempt(t, t.block({ t.let(2, lambda), t.integer() }), t.integer());
                },
            .message = "unknown target (try 1)",
        },
        {
            .rule = "from a lambda, which is a function of its own",
            .build =
                [](TestTree& t) {
                    return t.lambda({ TestTree::param(1, t.i64) }, leave(t, {}, t.option(t.i64)));
                },
            .message = "",
        },
        {
            .rule = "out of a lazy to a tryWith",
            .build =
                [](TestTree& t) {
                    return attempt(
                        t,
                        t.block({ t.let(2, lazyOf(t, leave(t, TryId { 1 }, t.i64))), t.integer() }),
                        t.integer());
                },
            .message = "exitWith leaves a lazy",
        },
        {
            .rule = "out of a lazy from the function",
            .build =
                [](TestTree& t) {
                    return t.block({
                        t.let(2, lazyOf(t, leave(t, {}, t.i64))),
                        t.add(CaseExpr { "None" }, t.option(t.i64)),
                    });
                },
            .message = "exitWith leaves a lazy",
        },
        {
            .rule = "out of a seq",
            .build =
                [](TestTree& t) {
                    return t.block({
                        t.let(2, seqOf(t, leave(t, {}, t.unit))),
                        t.add(CaseExpr { "None" }, t.option(t.i64)),
                    });
                },
            .message = "exitWith leaves a seq",
        },
        {
            .rule = "out of a finally",
            .build =
                [](TestTree& t) {
                    return finallyOf(t, t.add(CaseExpr { "None" }, t.option(t.i64)), leave(t, {}, t.unit));
                },
            .message = "exitWith leaves a finally part",
        },
        {
            .rule = "out of a finally to a tryWith around it",
            .build =
                [](TestTree& t) {
                    return attempt(t, finallyOf(t, t.integer(), leave(t, TryId { 1 }, t.unit)), t.integer());
                },
            .message = "exitWith leaves a finally part",
        },
        {
            .rule = "to a tryWith inside the finally",
            .build =
                [](TestTree& t) {
                    return finallyOf(t, t.integer(), attempt(t, leave(t, TryId { 1 }, t.unit), t.nothing()));
                },
            .message = "",
        },
        {
            .rule = "two tryWith with one number",
            .build =
                [](TestTree& t) { return attempt(t, attempt(t, t.integer(), t.integer()), t.integer()); },
            .message = "the number of (try 1) is used twice",
        },
        {
            .rule = "the same number in a lambda",
            .build =
                [](TestTree& t) {
                    auto const lambda =
                        t.lambda({ TestTree::param(1, t.i64) }, attempt(t, t.integer(), t.integer()));
                    return attempt(t, t.block({ t.let(2, lambda), t.integer() }), t.integer());
                },
            .message = "",
        },
    });
}

TEST_CASE("Validator.exitWith_in_main")
{
    auto t = TestTree {};
    auto const text = t.add(CaseExpr { "Error" }, t.result(t.i64, t.str), { t.text() });
    t.main({
        t.add(
            IfExpr {}, t.unit, { t.flag(), t.add(ExitWithExpr {}, t.unit, { text }), leave(t, {}, t.unit) }),
    });
    CHECK_THAT(t.messages(), Catch::Matchers::IsEmpty());
    t.main({ t.add(ExitWithExpr {}, t.unit, { t.integer() }) });
    CHECK(t.messages() == Messages { "child 1 of exitWith has type i64, expected an option or a result" });
}

TEST_CASE("Validator.yield")
{
    static auto const one = [](TestTree& t) {
        return t.add(YieldExpr {}, t.unit, { t.integer() });
    };
    checkAll({
        {
            .rule = "in a loop in a seq",
            .build = [](TestTree& t) { return seqOf(t, loop(t, one(t))); },
            .message = "",
        },
        {
            .rule = "outside",
            .build = [](TestTree& t) { return one(t); },
            .message = "yield stands outside a seq",
        },
        {
            .rule = "yieldAll outside",
            .build =
                [](TestTree& t) {
                    return t.add(YieldAllExpr {}, t.unit, { t.add(ListExpr {}, t.list(t.i64)) });
                },
            .message = "yieldAll stands outside a seq",
        },
        {
            .rule = "in a lambda in a seq",
            .build =
                [](TestTree& t) {
                    return seqOf(
                        t,
                        t.block({ t.let(2, t.lambda({ TestTree::param(1, t.i64) }, one(t))), t.nothing() }));
                },
            .message = "yield stands outside a seq",
        },
        {
            .rule = "in a lazy in a seq",
            .build =
                [](TestTree& t) { return seqOf(t, t.block({ t.let(2, lazyOf(t, one(t))), t.nothing() })); },
            .message = "yield stands outside a seq",
        },
        {
            .rule = "of another type",
            .build = [](TestTree& t) { return seqOf(t, t.add(YieldExpr {}, t.unit, { t.text() })); },
            .message = "child 1 of yield has type str, expected i64",
        },
        {
            .rule = "yieldAll of a number",
            .build = [](TestTree& t) { return seqOf(t, t.add(YieldAllExpr {}, t.unit, { t.integer() })); },
            .message = "child 1 of yieldAll has type i64, expected a seq or list of i64",
        },
        {
            .rule = "yieldAll of another type",
            .build =
                [](TestTree& t) {
                    return seqOf(t, t.add(YieldAllExpr {}, t.unit, { t.add(ListExpr {}, t.list(t.str)) }));
                },
            .message = "child 1 of yieldAll has type (list str), expected a seq or list of i64",
        },
        {
            .rule = "yieldAll of a seq",
            .build =
                [](TestTree& t) {
                    return seqOf(t, t.add(YieldAllExpr {}, t.unit, { seqOf(t, t.nothing()) }));
                },
            .message = "",
        },
    });
}

namespace
{

ExprId yieldOne(TestTree& t)
{
    return t.add(YieldExpr {}, t.unit, { t.integer() });
}

ExprId yieldAllOfNothing(TestTree& t)
{
    return t.add(YieldAllExpr {}, t.unit, { t.add(ListExpr {}, t.list(t.i64)) });
}

/// A place in the body of a `seq`.
struct YieldPlace
{
    std::string name;                               ///< The name of the place.
    std::function<ExprId(TestTree&, ExprId)> build; ///< Puts an expression of type `unit` there.
};

/// @return The errors of a function that has a `yield` or `yieldAll` at a place in a `seq`.
Messages messagesWith(YieldPlace const& place, ExprId (*yield)(TestTree&))
{
    auto t = TestTree {};
    t.inFunction(seqOf(t, place.build(t, yield(t))));
    return t.messages();
}

} // namespace

TEST_CASE("Validator.places_that_can_yield")
{
    auto const place = GENERATE(values<YieldPlace>({
        { .name = "the body", .build = [](TestTree&, ExprId yield) { return yield; } },
        {
            .name = "first in a block",
            .build = [](TestTree& t, ExprId yield) { return t.block({ yield, t.nothing() }); },
        },
        {
            .name = "last in a block",
            .build = [](TestTree& t, ExprId yield) { return t.block({ t.nothing(), yield }); },
        },
        {
            .name = "then",
            .build = [](TestTree& t,
                        ExprId yield) { return t.add(IfExpr {}, t.unit, { t.flag(), yield, t.nothing() }); },
        },
        {
            .name = "else",
            .build = [](TestTree& t,
                        ExprId yield) { return t.add(IfExpr {}, t.unit, { t.flag(), t.nothing(), yield }); },
        },
        {
            .name = "an arm of match",
            .build =
                [](TestTree& t, ExprId yield) {
                    return t.matchOf(t.integer(), { { .pattern = t.any(t.i64), .body = yield } }, t.unit);
                },
        },
        { .name = "while", .build = loop },
        {
            .name = "forList",
            .build =
                [](TestTree& t, ExprId yield) {
                    return t.add(ForListExpr { .local = LocalId { 5 }, .name = "x" },
                                 t.unit,
                                 { t.add(ListExpr {}, t.list(t.i64)), yield });
                },
        },
        {
            .name = "forRange",
            .build =
                [](TestTree& t, ExprId yield) {
                    return t.add(ForRangeExpr { .local = LocalId { 5 }, .name = "x" },
                                 t.unit,
                                 { t.integer(), t.integer(), t.integer(), yield });
                },
        },
        {
            .name = "forSeq",
            .build =
                [](TestTree& t, ExprId yield) {
                    return t.add(ForSeqExpr { .local = LocalId { 5 }, .name = "x" },
                                 t.unit,
                                 { seqOf(t, t.nothing()), yield });
                },
        },
        {
            .name = "all of them",
            .build =
                [](TestTree& t, ExprId yield) {
                    auto const choice = t.add(IfExpr {}, t.unit, { t.flag(), yield, t.nothing() });
                    auto const arm = Arm { .pattern = t.any(t.i64), .guard = {}, .body = loop(t, choice) };
                    return t.block({ t.matchOf(t.integer(), { arm }, t.unit), t.nothing() });
                },
        },
    }));
    INFO(place.name);
    CHECK_THAT(messagesWith(place, yieldOne), Catch::Matchers::IsEmpty());
    CHECK_THAT(messagesWith(place, yieldAllOfNothing), Catch::Matchers::IsEmpty());
}

TEST_CASE("Validator.places_that_cannot_yield")
{
    auto const place = GENERATE(values<YieldPlace>({
        {
            .name = "an operand",
            .build =
                [](TestTree& t, ExprId yield) {
                    auto const same = t.add(CompareExpr { CompareOp::Eq }, t.boolean, { yield, t.nothing() });
                    return t.add(IfExpr {}, t.unit, { same, t.nothing(), t.nothing() });
                },
        },
        {
            .name = "an argument",
            .build =
                [](TestTree& t, ExprId yield) {
                    return t.call(t.builtin("ignore", t.fun({ t.unit }, t.unit), 1), t.unit, { yield });
                },
        },
        {
            .name = "the condition of if",
            .build =
                [](TestTree& t, ExprId yield) {
                    auto const condition = t.block({ yield, t.flag() });
                    return t.add(IfExpr {}, t.unit, { condition, t.nothing(), t.nothing() });
                },
        },
        {
            .name = "the condition of while",
            .build =
                [](TestTree& t, ExprId yield) {
                    return t.add(WhileExpr {}, t.unit, { t.block({ yield, t.flag() }), t.nothing() });
                },
        },
        {
            .name = "the list of a loop",
            .build =
                [](TestTree& t, ExprId yield) {
                    return t.add(ForListExpr { .local = LocalId { 5 }, .name = "x" },
                                 t.unit,
                                 { t.add(ListExpr {}, t.list(t.unit), { yield }), t.nothing() });
                },
        },
        {
            .name = "the value matched",
            .build =
                [](TestTree& t, ExprId yield) {
                    return t.matchOf(yield, { { .pattern = t.any(t.unit), .body = t.nothing() } }, t.unit);
                },
        },
        {
            .name = "a guard",
            .build =
                [](TestTree& t, ExprId yield) {
                    auto const guarded = Arm { .pattern = t.any(t.i64),
                                               .guard = t.block({ yield, t.flag() }),
                                               .body = t.nothing() };
                    auto const last = Arm { .pattern = t.any(t.i64), .guard = {}, .body = t.nothing() };
                    return t.matchOf(t.integer(), { guarded, last }, t.unit);
                },
        },
        {
            .name = "the value of let",
            .build = [](TestTree& t, ExprId yield) { return t.block({ t.let(5, yield), t.nothing() }); },
        },
        {
            .name = "the body of tryWith",
            .build = [](TestTree& t, ExprId yield) { return attempt(t, yield, t.nothing()); },
        },
        {
            .name = "a handler of tryWith",
            .build = [](TestTree& t, ExprId yield) { return attempt(t, t.nothing(), yield); },
        },
        {
            .name = "the body of tryFinally",
            .build = [](TestTree& t, ExprId yield) { return finallyOf(t, yield, t.nothing()); },
        },
        {
            .name = "the finally part",
            .build = [](TestTree& t, ExprId yield) { return finallyOf(t, t.nothing(), yield); },
        },
        {
            .name = "first in a block with cleanup",
            .build =
                [](TestTree& t, ExprId yield) {
                    t.file();
                    return t.block({ t.let(5, t.open()), yield, t.nothing() },
                                   { { .local = LocalId { 5 }, .close = BuiltinRef { "close" } } });
                },
        },
        {
            .name = "last in a block with cleanup",
            .build =
                [](TestTree& t, ExprId yield) {
                    t.file();
                    return t.block({ t.let(5, t.open()), yield },
                                   { { .local = LocalId { 5 }, .close = BuiltinRef { "close" } } });
                },
        },
        {
            .name = "in a loop under tryWith",
            .build = [](TestTree& t, ExprId yield) { return attempt(t, loop(t, yield), t.nothing()); },
        },
    }));
    INFO(place.name);
    CHECK(messagesWith(place, yieldOne) == Messages { "yield stands in a part of a seq where it may not" });
    CHECK(messagesWith(place, yieldAllOfNothing)
          == Messages { "yieldAll stands in a part of a seq where it may not" });
}

TEST_CASE("Validator.yield_in_an_inner_seq")
{
    // The operand of a yieldAll cannot yield for the outer seq, but a seq there has a body of its own.
    auto t = TestTree {};
    t.inFunction(seqOf(t, t.add(YieldAllExpr {}, t.unit, { seqOf(t, yieldOne(t)) })));
    CHECK_THAT(t.messages(), Catch::Matchers::IsEmpty());
}

// }}}
// {{{ tail calls

TEST_CASE("Validator.tail_calls")
{
    // Each body belongs to function 0, so it can call itself.
    static auto const self = TopLevelRef { BindingId { 0 } };
    static auto const inner = [](TestTree& t) {
        return t.call(self, t.i64, { t.integer() });
    };
    static auto const tail = [](TestTree& t) {
        return t.tailCall(self, t.i64, { t.integer() });
    };
    static auto const cannot = std::string { "a call of 'f' cannot be a tail call here" };
    static auto const must = std::string { "a call of 'f' is a tail call but not marked as one" };
    checkAll({
        { .rule = "the body", .build = [](TestTree& t) { return tail(t); }, .message = "" },
        { .rule = "the body, not marked", .build = [](TestTree& t) { return inner(t); }, .message = must },
        {
            .rule = "an indirect call as the body, not marked",
            .build =
                [](TestTree& t) {
                    auto const same = t.lambda({ TestTree::param(1, t.i64) }, t.local(1, t.i64));
                    return t.add(CallIndirectExpr {}, t.i64, { same, t.integer() });
                },
            .message = "an indirect call is a tail call but not marked as one",
        },
        {
            .rule = "an indirect call as a value of a let",
            .build =
                [](TestTree& t) {
                    auto const same = t.lambda({ TestTree::param(1, t.i64) }, t.local(1, t.i64));
                    auto const call =
                        t.add(CallIndirectExpr { CallPosition::Tail }, t.i64, { same, t.integer() });
                    return t.block({ t.let(2, call), t.integer() });
                },
            .message = "an indirect call cannot be a tail call here",
        },
        {
            .rule = "an argument",
            .build = [](TestTree& t) { return t.tailCall(self, t.i64, { tail(t) }); },
            .message = cannot,
        },
        {
            .rule = "an argument, not marked",
            .build = [](TestTree& t) { return t.tailCall(self, t.i64, { inner(t) }); },
            .message = "",
        },
        {
            .rule = "the end of a block",
            .build = [](TestTree& t) { return t.block({ t.nothing(), tail(t) }); },
            .message = "",
        },
        {
            .rule = "the value of a let",
            .build = [](TestTree& t) { return t.block({ t.let(1, tail(t)), t.integer() }); },
            .message = cannot,
        },
        {
            .rule = "the branches of an if",
            .build = [](TestTree& t) { return t.add(IfExpr {}, t.i64, { t.flag(), tail(t), inner(t) }); },
            .message = must,
        },
        {
            .rule = "an arm of a match",
            .build =
                [](TestTree& t) {
                    return t.matchOf(t.integer(), { { .pattern = t.any(t.i64), .body = tail(t) } }, t.i64);
                },
            .message = "",
        },
        {
            .rule = "the body of a tryWith",
            .build = [](TestTree& t) { return attempt(t, tail(t), t.integer()); },
            .message = cannot,
        },
        {
            .rule = "a handler of a tryWith",
            .build = [](TestTree& t) { return attempt(t, t.integer(), tail(t)); },
            .message = "",
        },
        {
            .rule = "the body of a tryFinally",
            .build = [](TestTree& t) { return finallyOf(t, tail(t), t.nothing()); },
            .message = cannot,
        },
        {
            .rule = "the body of a tryFinally, not marked",
            .build = [](TestTree& t) { return finallyOf(t, inner(t), t.nothing()); },
            .message = "",
        },
        {
            .rule = "the right side of an and that is not the result",
            .build =
                [](TestTree& t) {
                    auto const isEven = t.builtin("isEven", t.fun({ t.i64 }, t.boolean), 1);
                    auto const right = t.tailCall(isEven, t.boolean, { t.integer() });
                    return t.block(
                        { t.let(1, t.add(AndExpr {}, t.boolean, { t.flag(), right })), t.integer() });
                },
            .message = "a call of 'isEven' cannot be a tail call here",
        },
        {
            .rule = "the end of a lazy",
            .build = [](TestTree& t) { return t.block({ t.let(1, lazyOf(t, tail(t))), t.integer() }); },
            .message = cannot,
        },
    });
}

TEST_CASE("Validator.tail_calls_where_the_interface_leaves_it_open")
{
    // The right side of `and` and the value that leaves the function: marked or not, both are fine.
    auto const position = GENERATE(CallPosition::Inner, CallPosition::Tail);
    auto t = TestTree {};
    auto const again = [&](TypeId type) {
        return t.add(
            CallDirectExpr {
                .target = TopLevelRef { BindingId { 0 } },
                .typeArguments = {},
                .position = position,
            },
            type,
            { t.integer() });
    };
    SECTION("and")
    {
        t.inFunction(t.add(AndExpr {}, t.boolean, { t.flag(), again(t.boolean) }));
    }
    SECTION("exitWith function")
    {
        t.inFunction(t.add(ExitWithExpr {}, t.option(t.i64), { again(t.option(t.i64)) }));
    }
    CHECK_THAT(t.messages(), Catch::Matchers::IsEmpty());
}

TEST_CASE("Validator.tail_calls_and_cleanup")
{
    auto t = TestTree {};
    t.file();
    auto const cleanup =
        std::vector<LocalCleanup> { { .local = LocalId { 1 }, .close = BuiltinRef { "close" } } };
    auto const self = TopLevelRef { BindingId { 0 } };
    SECTION("at the end of a block with cleanup")
    {
        t.inFunction(t.block({ t.let(1, t.open()), t.tailCall(self, t.i64, { t.integer() }) }, cleanup));
        CHECK(t.messages() == Messages { "a call of 'f' cannot be a tail call here" });
    }
    SECTION("in a branch at the end of such a block")
    {
        auto const branch =
            t.add(IfExpr {}, t.i64, { t.flag(), t.tailCall(self, t.i64, { t.integer() }), t.integer() });
        t.inFunction(t.block({ t.let(1, t.open()), branch }, cleanup));
        CHECK(t.messages() == Messages { "a call of 'f' cannot be a tail call here" });
    }
}

TEST_CASE("Validator.a_tail_call_as_the_value_of_exitWith")
{
    auto t = TestTree {};
    t.file();
    auto const maybe = t.option(t.i64);
    auto const find = t.builtin("find", t.fun({ t.i64 }, maybe), 1);
    auto const leaveWithCall = [&](TypeId type) {
        return t.add(ExitWithExpr {}, type, { t.tailCall(find, maybe, { t.integer() }) });
    };
    auto const cannot = Messages { "a call of 'find' cannot be a tail call here" };
    SECTION("without cleanup")
    {
        t.inFunction(leaveWithCall(maybe));
        CHECK_THAT(t.messages(), Catch::Matchers::IsEmpty());
    }
    SECTION("where a call that stays could not be one")
    {
        t.inFunction(t.block({ t.let(1, leaveWithCall(maybe)), t.add(CaseExpr { "None" }, maybe) }));
        CHECK_THAT(t.messages(), Catch::Matchers::IsEmpty());
    }
    SECTION("under cleanup of a block")
    {
        t.inFunction(t.block({ t.let(1, t.open()), leaveWithCall(maybe) },
                             { { .local = LocalId { 1 }, .close = BuiltinRef { "close" } } }));
        CHECK(t.messages() == cannot);
    }
    SECTION("in the body of a tryFinally")
    {
        t.inFunction(finallyOf(t, leaveWithCall(maybe), t.nothing()));
        CHECK(t.messages() == cannot);
    }
    SECTION("in the body of a tryWith")
    {
        t.inFunction(attempt(t, leaveWithCall(maybe), t.add(CaseExpr { "None" }, maybe)));
        CHECK(t.messages() == cannot);
    }
    SECTION("in a lambda under cleanup, which is a function of its own")
    {
        auto const lambda = t.lambda({ TestTree::param(2, t.i64) }, leaveWithCall(maybe));
        t.inFunction(t.block({ t.let(1, t.open()), t.let(3, lambda), t.integer() },
                             { { .local = LocalId { 1 }, .close = BuiltinRef { "close" } } }));
        CHECK_THAT(t.messages(), Catch::Matchers::IsEmpty());
    }
    SECTION("in main")
    {
        t.main({ leaveWithCall(t.unit) });
        CHECK(t.messages() == cannot);
    }
}

TEST_CASE("Validator.tail_calls_in_main_and_seq")
{
    auto t = TestTree {};
    auto const print = t.builtin("print", t.fun({ t.i64 }, t.unit), 1);
    SECTION("main")
    {
        t.main({ t.tailCall(print, t.unit, { t.integer() }) });
        CHECK(t.messages() == Messages { "a call of 'print' cannot be a tail call here" });
    }
    SECTION("seq")
    {
        t.inFunction(seqOf(t, t.tailCall(print, t.unit, { t.integer() })));
        CHECK(t.messages() == Messages { "a call of 'print' cannot be a tail call here" });
    }
    SECTION("a lambda in main")
    {
        auto const lambda =
            t.lambda({ TestTree::param(1, t.i64) }, t.tailCall(print, t.unit, { t.integer() }));
        t.main({ t.block({ t.let(2, lambda), t.nothing() }) });
        CHECK_THAT(t.messages(), Catch::Matchers::IsEmpty());
    }
}

// }}}
// {{{ order of references

TEST_CASE("Validator.functions_refer_to_earlier_bindings")
{
    auto t = TestTree {};
    auto const callOf = [&](uint32_t number) {
        return t.tailCall(TopLevelRef { BindingId { number } }, t.i64, { t.integer() });
    };
    auto const define = [&](uint32_t callee, std::optional<BindingId> group = {}) {
        return t.function("f", { TestTree::param(0, t.i64) }, callOf(callee), {}, group);
    };
    SECTION("itself and an earlier one")
    {
        define(0);
        define(0);
        CHECK_THAT(t.messages(), Catch::Matchers::IsEmpty());
    }
    SECTION("a later one")
    {
        define(1);
        define(1);
        CHECK(t.messages() == Messages { "'f' is used before its definition" });
    }
    SECTION("a later one of its group")
    {
        define(1, BindingId { 0 });
        define(0, BindingId { 0 });
        CHECK_THAT(t.messages(), Catch::Matchers::IsEmpty());
    }
    SECTION("a later one of another group")
    {
        define(3, BindingId { 0 });
        define(0, BindingId { 0 });
        define(0, BindingId { 2 });
        define(0, BindingId { 2 });
        CHECK(t.messages() == Messages { "'f' is used before its definition" });
    }
    SECTION("a later one, called partially")
    {
        auto const later = BindingId { 1 };
        t.function("g",
                   { TestTree::param(0, t.i64) },
                   t.add(PartialExpr { .target = TopLevelRef { later }, .typeArguments = {} },
                         t.fun({ t.i64 }, t.i64),
                         { t.integer() }));
        t.function("h", { TestTree::param(0, t.i64), TestTree::param(1, t.i64) }, t.integer());
        CHECK(t.messages() == Messages { "'h' is used before its definition" });
    }
    SECTION("an assignment to a later value")
    {
        auto const later = BindingId { 1 };
        t.function("g",
                   { TestTree::param(0, t.i64) },
                   t.add(AssignExpr { TopLevelRef { later } }, t.unit, { t.integer() }));
        t.tree.addBinding({ .name = "a", .type = t.i64, .isMutable = true, .definition = Value {} });
        t.main({ t.init(later, t.integer()) });
        CHECK(t.messages() == Messages { "'a' is used before its definition" });
    }
    SECTION("a later value, from a group")
    {
        auto const a = BindingId { 2 };
        t.function("g", { TestTree::param(0, t.i64) }, t.topLevel(a, t.i64), {}, BindingId { 0 });
        define(0, BindingId { 0 });
        t.value("a", t.i64);
        t.main({ t.init(a, t.integer()) });
        CHECK(t.messages() == Messages { "'a' is used before its definition" });
    }
    SECTION("a later value")
    {
        auto const a = BindingId { 1 };
        t.function("g", { TestTree::param(0, t.i64) }, t.topLevel(a, t.i64));
        t.value("a", t.i64);
        t.main({ t.init(a, t.integer()) });
        CHECK(t.messages() == Messages { "'a' is used before its definition" });
    }
    SECTION("an earlier value")
    {
        auto const a = t.value("a", t.i64);
        t.function("g", { TestTree::param(0, t.i64) }, t.topLevel(a, t.i64));
        t.main({ t.init(a, t.integer()) });
        CHECK_THAT(t.messages(), Catch::Matchers::IsEmpty());
    }
    SECTION("initTopLevel in a function")
    {
        auto const a = t.value("a", t.i64);
        t.function("g", { TestTree::param(0, t.i64) }, t.init(a, t.integer()));
        t.main({ t.init(a, t.integer()) });
        CHECK(t.messages() == Messages { "initTopLevel stands outside main" });
    }
}

TEST_CASE("Validator.main_initialises_values_before_their_use")
{
    auto t = TestTree {};
    auto const a = t.value("a", t.i64);
    auto const print = t.function("print", { TestTree::param(0, t.i64) }, t.nothing());
    auto const b = t.value("b", t.i64);
    auto const printOf = [&](ExprId value) {
        return t.call(TopLevelRef { print }, t.unit, { value });
    };
    auto const expect = [&](std::vector<ExprId> statements, Messages const& messages) {
        t.main(std::move(statements));
        CHECK(t.messages() == messages);
    };
    auto const leaveMain = [&] {
        return leave(t, {}, t.unit);
    };
    auto const initA = [&] {
        return t.init(a, t.integer());
    };
    auto const initB = [&] {
        return t.init(b, t.integer());
    };
    auto const choose = [&](ExprId first, ExprId second) {
        return t.add(IfExpr {}, t.unit, { t.flag(), first, second });
    };
    auto const notYet = Messages { "'print' is used before 'a' is initialised" };
    auto const repeated = Messages { "initTopLevel stands in a loop" };

    SECTION("in order")
    {
        expect({ initA(), printOf(t.topLevel(a, t.i64)), initB() }, {});
    }
    SECTION("a function before an earlier value")
    {
        expect({ printOf(t.integer()), initA(), initB() }, notYet);
    }
    SECTION("a value before its initialisation")
    {
        expect({ initA(), printOf(t.topLevel(b, t.i64)), initB() },
               { "'b' is used before it is initialised" });
    }
    SECTION("a value in its own initialisation")
    {
        expect({ t.init(a, t.topLevel(a, t.i64)), initB() }, { "'a' is used before it is initialised" });
    }
    SECTION("in a lambda")
    {
        auto const lambda = t.lambda({ TestTree::param(1, t.i64) },
                                     t.tailCall(TopLevelRef { print }, t.unit, { t.local(1, t.i64) }));
        expect({ t.block({ t.let(2, lambda), t.nothing() }), initA(), initB() }, notYet);
    }
    SECTION("initialised in one branch only")
    {
        expect({ choose(initA(), t.nothing()), printOf(t.integer()), initB() }, notYet);
    }
    SECTION("initialised in one branch, while the other leaves")
    {
        expect({ choose(leaveMain(), initA()), printOf(t.integer()), initB() }, {});
    }
    SECTION("used within the branch that initialises")
    {
        expect({ choose(t.block({ initA(), printOf(t.integer()) }), t.nothing()), initB() }, {});
    }
    SECTION("initialised in the other branch")
    {
        expect({ choose(initA(), printOf(t.integer())), initB() }, notYet);
    }
    SECTION("initialised in a loop")
    {
        expect({ loop(t, initA()), initB() }, repeated);
    }
    SECTION("initialised in a loop over a list")
    {
        auto const list = t.add(ListExpr {}, t.list(t.i64));
        expect(
            {
                t.add(ForListExpr { .local = LocalId { 1 }, .name = "x" }, t.unit, { list, initA() }),
                initB(),
            },
            repeated);
    }
    SECTION("initialised in a guard")
    {
        auto const guard = t.block({ initA(), t.flag() });
        expect(
            {
                t.matchOf(t.integer(),
                          {
                              { .pattern = t.any(t.i64), .guard = guard, .body = t.nothing() },
                              { .pattern = t.any(t.i64), .body = t.nothing() },
                          },
                          t.unit),
                printOf(t.integer()),
                initB(),
            },
            notYet);
    }
    SECTION("initialised on the right side of and")
    {
        auto const right = t.block({ initA(), t.flag() });
        auto const both = t.add(AndExpr {}, t.boolean, { t.flag(), right });
        expect({ t.block({ t.let(1, both), t.nothing() }), printOf(t.integer()), initB() }, notYet);
    }
    SECTION("initialised on the left side of and")
    {
        auto const left = t.block({ initA(), t.flag() });
        auto const both = t.add(AndExpr {}, t.boolean, { left, t.flag() });
        expect({ t.block({ t.let(1, both), t.nothing() }), printOf(t.integer()), initB() }, {});
    }
    SECTION("initialised in one branch of a branch")
    {
        expect({ choose(choose(initA(), t.nothing()), leaveMain()), printOf(t.integer()), initB() }, notYet);
    }
    SECTION("initialised in one branch, while the other has branches that go on")
    {
        expect({ choose(choose(t.nothing(), t.nothing()), initA()), printOf(t.integer()), initB() }, notYet);
    }
    SECTION("initialised in one branch, while a loop in the other may not run")
    {
        expect({ choose(loop(t, leaveMain()), initA()), printOf(t.integer()), initB() }, notYet);
    }
    SECTION("initialised in one branch, while all arms of the other leave after a guard")
    {
        auto const arms = std::vector<Arm> {
            { .pattern = t.any(t.i64), .guard = t.flag(), .body = leaveMain() },
            { .pattern = t.any(t.i64), .body = leaveMain() },
        };
        expect({ choose(t.matchOf(t.integer(), arms, t.unit), initA()), printOf(t.integer()), initB() }, {});
    }
    SECTION("initialised in one branch, while the other leaves at its start")
    {
        expect({ choose(t.block({ leaveMain(), t.nothing() }), initA()), printOf(t.integer()), initB() }, {});
    }
    SECTION("initialised in one branch, while both branches of the other leave")
    {
        expect({ choose(choose(leaveMain(), leaveMain()), initA()), printOf(t.integer()), initB() }, {});
    }
    SECTION("a later value that is initialised first")
    {
        expect({ initB(), t.block({ t.let(1, t.topLevel(b, t.i64)), t.nothing() }), initA() }, {});
    }
    SECTION("called partially before it can be")
    {
        auto const both =
            t.function("both", { TestTree::param(0, t.i64), TestTree::param(1, t.i64) }, t.nothing());
        auto const partial = t.add(PartialExpr { .target = TopLevelRef { both }, .typeArguments = {} },
                                   t.fun({ t.i64 }, t.unit),
                                   { t.integer() });
        expect({ initA(), t.block({ t.let(1, partial), t.nothing() }), initB() },
               { "'both' is used before 'b' is initialised" });
    }
    SECTION("initialised in a branch in a loop")
    {
        expect({ loop(t, choose(initA(), t.nothing())), initB() }, repeated);
    }
    SECTION("initialised in a finally in a loop")
    {
        expect({ loop(t, finallyOf(t, t.nothing(), initA())), initB() }, repeated);
    }
    SECTION("initialised in the condition of a loop")
    {
        auto const condition = t.block({ initA(), t.flag() });
        expect({ t.add(WhileExpr {}, t.unit, { condition, t.nothing() }), initB() }, repeated);
    }
    SECTION("initialised in the list that a loop goes over")
    {
        auto const list = t.block({ initA(), t.add(ListExpr {}, t.list(t.i64)) });
        auto const over =
            t.add(ForListExpr { .local = LocalId { 1 }, .name = "x" }, t.unit, { list, t.nothing() });
        expect({ over, printOf(t.integer()), initB() }, {});
    }
    SECTION("initialised in an arm of a match")
    {
        auto const arm = Arm { .pattern = t.bind(1, t.i64), .body = t.init(a, t.local(1, t.i64)) };
        expect({ t.matchOf(t.integer(), { arm }, t.unit), printOf(t.integer()), initB() }, {});
    }
    SECTION("initialised in a tryWith whose handler goes on")
    {
        expect({ attempt(t, initA(), t.nothing()), printOf(t.integer()), initB() }, notYet);
    }
    SECTION("initialised in a tryWith whose handler leaves")
    {
        expect({ attempt(t, initA(), leaveMain()), printOf(t.integer()), initB() }, {});
    }
    SECTION("initialised in a tryFinally and used after it")
    {
        expect({ finallyOf(t, initA(), t.nothing()), printOf(t.integer()), initB() }, {});
    }
    SECTION("initialised in a tryFinally and used in its finally")
    {
        expect({ finallyOf(t, initA(), printOf(t.integer())), initB() }, notYet);
    }
    SECTION("initialised in a lambda")
    {
        auto const lambda = t.lambda({ TestTree::param(1, t.i64) }, initA());
        expect({ t.block({ t.let(2, lambda), t.nothing() }), initB() },
               { "initTopLevel stands outside main", "'a' is never initialised" });
    }
    SECTION("initialised in a lazy")
    {
        expect({ t.block({ t.let(2, lazyOf(t, initA())), t.nothing() }), initB() },
               { "initTopLevel stands outside main", "'a' is never initialised" });
    }
    SECTION("initialised in a seq")
    {
        expect({ t.block({ t.let(2, seqOf(t, initA())), t.nothing() }), initB() },
               { "initTopLevel stands outside main", "'a' is never initialised" });
    }
}

TEST_CASE("Validator.closing_functions_run_after_the_values_they_can_read")
{
    auto t = TestTree {};
    auto const type = t.named("", "File");
    auto const open = t.builtin("open", t.fun({ t.unit }, type), 1);
    auto const file = t.value("file", type);
    auto const a = t.value("a", t.i64);
    auto const close = t.function("close", { TestTree::param(0, type) }, t.nothing());
    t.tree.addTypeDecl(
        { .module = "", .name = "File", .closedBy = TopLevelRef { close }, .definition = OpaqueDecl {} });
    auto const initFile = [&] {
        return t.init(file, t.call(open, type, { t.nothing() }));
    };
    auto const cleanup = std::vector<BindingCleanup> { { .binding = file, .close = TopLevelRef { close } } };
    SECTION("all are initialised when there is something to close")
    {
        t.main({ t.init(a, t.integer()), initFile() }, cleanup);
        CHECK_THAT(t.messages(), Catch::Matchers::IsEmpty());
    }
    SECTION("main can end before one is initialised")
    {
        t.main({ initFile(), t.init(a, t.integer()) }, cleanup);
        CHECK(t.messages() == Messages { "'close' is used before 'a' is initialised" });
    }
    SECTION("a block that closes too early")
    {
        auto const block = t.block({ t.let(0, t.call(open, type, { t.nothing() })), t.nothing() },
                                   { { .local = LocalId { 0 }, .close = TopLevelRef { close } } });
        t.main({ initFile(), block, t.init(a, t.integer()) });
        CHECK(t.messages() == Messages { "'close' is used before 'a' is initialised" });
    }
}

// }}}
