// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_container_properties.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <format>
#include <functional>
#include <limits>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <typedtree/TestTree.hpp>

using namespace endo::typedtree;
using namespace endo::typedtree::test;
using Catch::Matchers::ContainsSubstring;

namespace
{

/// Builds the tree of docs/internals/typed-tree.md: `let inc x = x + 1`, then `println (inc 41)`.
Tree incTree()
{
    auto t = TestTree { FileKind::Script, "inc.endo" };
    auto const println = t.builtin("println", t.fun({ t.variable(0) }, t.unit), 1, { {} });
    auto const sum = t.add(
        ArithExpr { ArithOp::Add }, t.i64, { t.local(0, t.i64), t.integer("1") }, { MarkKind::Overflow });
    auto const inc = t.function("inc", { TestTree::param(0, t.i64) }, sum);
    auto const call = t.call(TopLevelRef { inc }, t.i64, { t.integer("41") });
    t.main({ t.add(CallDirectExpr { .target = println, .typeArguments = { t.i64 } }, t.unit, { call }) });
    return std::move(t.tree);
}

/// @return A statement that ignores a value of any type. Lists the built-in it needs.
ExprId ignore(TestTree& t, ExprId value)
{
    if (!t.tree.findUsedFunction(BuiltinRef { "ignore" }))
        t.builtin("ignore", t.fun({ t.variable(0) }, t.unit), 1, { {} });
    return t.add(
        CallDirectExpr { .target = BuiltinRef { "ignore" }, .typeArguments = { t.tree.expr(value).type } },
        t.unit,
        { value });
}

/// Checks that each body gives exactly the one error it names.
void checkAll(std::initializer_list<BrokenBody> cases)
{
    for (auto const& broken: cases)
    {
        INFO(broken.rule);
        auto t = TestTree {};
        t.inFunction(broken.build(t));
        CHECK(t.messages() == Messages { broken.message });
    }
}

} // namespace

TEST_CASE("Validator.accepts_the_example_of_the_document")
{
    CHECK(messagesOf(incTree()).empty());
}

TEST_CASE("Validator.a_moved_tree_stays_valid")
{
    auto original = incTree();
    auto const moved = std::move(original);
    CHECK(messagesOf(moved).empty());
    CHECK(moved.fileName() == "inc.endo");
}

TEST_CASE("Tree.a_function_can_know_its_number_before_it_is_declared")
{
    auto t = TestTree {};
    t.value("first", t.i64);
    auto const self = t.tree.nextBindingId();
    CHECK(self == BindingId { 1 });
    CHECK(t.inFunction(t.tailCall(TopLevelRef { self }, t.i64, { t.local(0, t.i64) })) == self);
    CHECK(t.tree.nextBindingId() == BindingId { 2 });
}

TEST_CASE("Validator.errors_name_the_expression")
{
    auto t = TestTree {};
    auto const wrong = t.add(NotExpr {}, t.boolean, { t.integer() });
    t.inFunction(wrong);
    auto const errors = validate(t.tree);
    REQUIRE(errors.size() == 1);
    CHECK(errors.front().where == wrong);
}

// {{{ structure

TEST_CASE("Validator.structure")
{
    auto t = TestTree {};
    SECTION("unknown child")
    {
        t.inFunction(t.add(NotExpr {}, t.boolean, { ExprId { 99 } }));
        CHECK(t.messages() == Messages { "unknown expression 99" });
    }
    SECTION("unknown type")
    {
        t.inFunction(t.block({ t.add(UnitExpr {}, TypeId { 99 }), t.nothing() }));
        CHECK(t.messages() == Messages { "unknown type 99" });
    }
    SECTION("unknown pattern")
    {
        t.inFunction(t.matchOf(t.integer(), { { .pattern = PatternId { 99 }, .body = t.integer() } }, t.i64));
        CHECK(t.messages() == Messages { "unknown pattern 99" });
    }
    SECTION("unknown mark")
    {
        t.inFunction(t.tree.addExpr({
            .kind = UnreachableExpr {},
            .type = t.i64,
            .range = TestTree::Range,
            .children = {},
            .marks = { MarkId { 99 } },
        }));
        CHECK(t.messages() == Messages { "unknown mark 99" });
    }
    SECTION("an expression with two parents")
    {
        auto const shared = t.flag();
        t.inFunction(t.add(AndExpr {}, t.boolean, { shared, shared }));
        CHECK_THAT(t.messages().at(0), ContainsSubstring("more than one parent"));
    }
    SECTION("a statement of main that is also a child")
    {
        auto const shared = t.nothing();
        t.main({ shared, t.block({ shared }) });
        CHECK_THAT(t.messages().at(0), ContainsSubstring("more than one parent"));
    }
    SECTION("a pattern with two parents")
    {
        auto const shared = t.any(t.i64);
        t.inFunction(t.matchOf(
            t.integer(),
            { { .pattern = shared, .body = t.integer() }, { .pattern = shared, .body = t.integer() } },
            t.i64));
        CHECK_THAT(t.messages().at(0), ContainsSubstring("more than one parent"));
    }
    SECTION("the same mark on two expressions")
    {
        auto const mark = t.tree.addMark({ .kind = MarkKind::Unreachable, .range = TestTree::Range });
        auto const dead = [&] {
            return t.tree.addExpr({
                .kind = UnreachableExpr {},
                .type = t.unit,
                .range = TestTree::Range,
                .children = {},
                .marks = { mark },
            });
        };
        t.main({ dead(), dead() });
        CHECK(t.messages() == Messages { "mark 0 is used twice" });
    }
    SECTION("a mark with a range of its own")
    {
        auto const mark = t.tree.addMark({
            .kind = MarkKind::Unreachable,
            .range = { .line = 7, .column = 1, .endLine = 7, .endColumn = 2 },
        });
        t.main({
            t.tree.addExpr({
                .kind = UnreachableExpr {},
                .type = t.unit,
                .range = TestTree::Range,
                .children = {},
                .marks = { mark },
            }),
        });
        CHECK(t.messages() == Messages { "mark 0 has another range than its expression" });
    }
    SECTION("a range that starts at 0")
    {
        t.main({
            t.tree.addExpr({
                .kind = UnitExpr {},
                .type = t.unit,
                .range = { .line = 1, .column = 0, .endLine = 1, .endColumn = 2 },
                .children = {},
            }),
        });
        CHECK(t.messages() == Messages { "unit has an invalid range" });
    }
    SECTION("a range that ends before it starts")
    {
        t.main({
            t.tree.addExpr({
                .kind = UnitExpr {},
                .type = t.unit,
                .range = { .line = 2, .column = 1, .endLine = 1, .endColumn = 5 },
                .children = {},
            }),
        });
        CHECK(t.messages() == Messages { "unit has an invalid range" });
    }
    SECTION("a type that refers to a later one")
    {
        t.tree.types().intern(ListType { TypeId { 99 } });
        CHECK(t.messages() == Messages { "type 8 refers to type 99, which does not come before it" });
    }
    SECTION("a type that refers to itself")
    {
        t.tree.types().intern(ListType { TypeId { 8 } });
        CHECK(t.messages() == Messages { "type 8 refers to type 8, which does not come before it" });
    }
    SECTION("a tuple type with one element")
    {
        t.tuple({ t.i64 });
        CHECK(t.messages() == Messages { "type 8 is a tuple with less than two elements" });
    }
    SECTION("an expression that nothing refers to is ignored")
    {
        t.add(NotExpr {}, TypeId { 99 }, { ExprId { 99 } });
        CHECK(t.messages().empty());
    }
}

TEST_CASE("Validator.child_counts_of_every_kind")
{
    // The numbers of the document. A kind whose children have names is given one name.
    struct Row
    {
        std::variant<ExprKind, PatternKind> kind;
        std::string name;
        std::size_t least {};
        std::optional<std::size_t> most; ///< Empty if there is no limit.
    };

    auto const x = std::vector<std::string> { "x" };
    auto const none = std::optional<std::size_t> {};
    auto const rows = std::vector<Row> {
        { .kind = ExprKind { IntExpr {} }, .name = "int", .least = 0, .most = 0 },
        { .kind = ExprKind { FloatExpr {} }, .name = "float", .least = 0, .most = 0 },
        { .kind = ExprKind { StringExpr {} }, .name = "string", .least = 0, .most = 0 },
        { .kind = ExprKind { BoolExpr {} }, .name = "bool", .least = 0, .most = 0 },
        { .kind = ExprKind { UnitExpr {} }, .name = "unit", .least = 0, .most = 0 },
        { .kind = ExprKind { LocalExpr {} }, .name = "local", .least = 0, .most = 0 },
        { .kind = ExprKind { TopLevelExpr {} }, .name = "topLevel", .least = 0, .most = 0 },
        { .kind = ExprKind { ImportExpr {} }, .name = "import", .least = 0, .most = 0 },
        { .kind = ExprKind { BuiltinExpr {} }, .name = "builtin", .least = 0, .most = 0 },
        { .kind = ExprKind { CallDirectExpr {} }, .name = "callDirect", .least = 0, .most = none },
        { .kind = ExprKind { PartialExpr {} }, .name = "partial", .least = 1, .most = none },
        { .kind = ExprKind { CallIndirectExpr {} }, .name = "callIndirect", .least = 2, .most = none },
        { .kind = ExprKind { LambdaExpr {} }, .name = "lambda", .least = 1, .most = 1 },
        { .kind = ExprKind { LetRecExpr { { {} } } }, .name = "letRec", .least = 1, .most = 1 },
        { .kind = ExprKind { ArithExpr {} }, .name = "arith", .least = 2, .most = 2 },
        { .kind = ExprKind { NegateExpr {} }, .name = "negate", .least = 1, .most = 1 },
        { .kind = ExprKind { CompareExpr {} }, .name = "compare", .least = 2, .most = 2 },
        { .kind = ExprKind { AndExpr {} }, .name = "and", .least = 2, .most = 2 },
        { .kind = ExprKind { OrExpr {} }, .name = "or", .least = 2, .most = 2 },
        { .kind = ExprKind { NotExpr {} }, .name = "not", .least = 1, .most = 1 },
        { .kind = ExprKind { ConvertExpr {} }, .name = "convert", .least = 1, .most = 1 },
        { .kind = ExprKind { IndexExpr {} }, .name = "index", .least = 2, .most = 2 },
        { .kind = ExprKind { BlockExpr {} }, .name = "block", .least = 1, .most = none },
        { .kind = ExprKind { LetExpr {} }, .name = "let", .least = 1, .most = 1 },
        { .kind = ExprKind { InitTopLevelExpr {} }, .name = "initTopLevel", .least = 1, .most = 1 },
        { .kind = ExprKind { AssignExpr {} }, .name = "assign", .least = 1, .most = 1 },
        { .kind = ExprKind { NewRefExpr {} }, .name = "newRef", .least = 1, .most = 1 },
        { .kind = ExprKind { ReadRefExpr {} }, .name = "readRef", .least = 1, .most = 1 },
        { .kind = ExprKind { WriteRefExpr {} }, .name = "writeRef", .least = 2, .most = 2 },
        { .kind = ExprKind { IfExpr {} }, .name = "if", .least = 3, .most = 3 },
        { .kind = ExprKind { MatchExpr {} }, .name = "match", .least = 1, .most = 1 },
        { .kind = ExprKind { WhileExpr {} }, .name = "while", .least = 2, .most = 2 },
        { .kind = ExprKind { ForListExpr {} }, .name = "forList", .least = 2, .most = 2 },
        { .kind = ExprKind { ForRangeExpr {} }, .name = "forRange", .least = 4, .most = 4 },
        { .kind = ExprKind { ForSeqExpr {} }, .name = "forSeq", .least = 2, .most = 2 },
        { .kind = ExprKind { BreakExpr {} }, .name = "break", .least = 0, .most = 0 },
        { .kind = ExprKind { ContinueExpr {} }, .name = "continue", .least = 0, .most = 0 },
        { .kind = ExprKind { TupleExpr {} }, .name = "tuple", .least = 2, .most = none },
        { .kind = ExprKind { ListExpr {} }, .name = "list", .least = 0, .most = none },
        { .kind = ExprKind { RecordExpr { x } }, .name = "record", .least = 1, .most = 1 },
        { .kind = ExprKind { UpdateRecordExpr { x } }, .name = "updateRecord", .least = 2, .most = 2 },
        { .kind = ExprKind { CaseExpr {} }, .name = "case", .least = 0, .most = none },
        { .kind = ExprKind { FieldExpr {} }, .name = "field", .least = 1, .most = 1 },
        { .kind = ExprKind { LazyExpr {} }, .name = "lazy", .least = 1, .most = 1 },
        { .kind = ExprKind { SeqExpr {} }, .name = "seq", .least = 1, .most = 1 },
        { .kind = ExprKind { YieldExpr {} }, .name = "yield", .least = 1, .most = 1 },
        { .kind = ExprKind { YieldAllExpr {} }, .name = "yieldAll", .least = 1, .most = 1 },
        { .kind = ExprKind { TryWithExpr {} }, .name = "tryWith", .least = 1, .most = 1 },
        { .kind = ExprKind { TryFinallyExpr {} }, .name = "tryFinally", .least = 2, .most = 2 },
        { .kind = ExprKind { ExitWithExpr {} }, .name = "exitWith", .least = 1, .most = 1 },
        { .kind = ExprKind { UnreachableExpr {} }, .name = "unreachable", .least = 0, .most = 0 },
        { .kind = ExprKind { CommandExpr {} }, .name = "command", .least = 0, .most = 0 },
        { .kind = PatternKind { WildcardPattern {} }, .name = "pattern wildcard", .least = 0, .most = 0 },
        { .kind = PatternKind { BindPattern {} }, .name = "pattern bind", .least = 0, .most = 0 },
        { .kind = PatternKind { LiteralPattern {} }, .name = "pattern literal", .least = 0, .most = 0 },
        { .kind = PatternKind { TuplePattern {} }, .name = "pattern tuple", .least = 2, .most = none },
        { .kind = PatternKind { ListPattern {} }, .name = "pattern list", .least = 0, .most = none },
        { .kind = PatternKind { ConsPattern {} }, .name = "pattern cons", .least = 2, .most = 2 },
        { .kind = PatternKind { RecordPattern { x } }, .name = "pattern record", .least = 1, .most = 1 },
        { .kind = PatternKind { CasePattern {} }, .name = "pattern case", .least = 0, .most = none },
        { .kind = PatternKind { OrPattern {} }, .name = "pattern or", .least = 2, .most = none },
        { .kind = PatternKind { AsPattern {} }, .name = "pattern as", .least = 1, .most = 1 },
    };
    // Every kind has a row.
    CHECK(rows.size() == std::variant_size_v<ExprKind> + std::variant_size_v<PatternKind>);

    for (auto const& row: rows)
    {
        // With `count` children, is there an error about their number?
        auto const isRejected = [&](std::size_t count) {
            auto t = TestTree {};
            if (auto const* kind = std::get_if<ExprKind>(&row.kind))
            {
                auto children = std::vector<ExprId> {};
                for ([[maybe_unused]] auto const index: std::views::iota(std::size_t { 0 }, count))
                    children.push_back(t.nothing());
                t.main({ t.add(*kind, t.unit, std::move(children)) });
            }
            else
            {
                auto children = std::vector<PatternId> {};
                for ([[maybe_unused]] auto const index: std::views::iota(std::size_t { 0 }, count))
                    children.push_back(t.any(t.unit));
                auto const pattern = t.pattern(std::get<PatternKind>(row.kind), t.unit, std::move(children));
                t.main({ t.matchOf(t.nothing(), { { .pattern = pattern, .body = t.nothing() } }, t.unit) });
            }
            auto const wrong = std::format("{} has {} {}, expected {}{}",
                                           row.name,
                                           count,
                                           count == 1 ? "child" : "children",
                                           row.most ? "" : "at least ",
                                           row.least);
            // The other errors come from the empty payload.
            return std::ranges::any_of(t.messages(), [&](auto const& message) { return message == wrong; });
        };
        INFO(row.name);
        CHECK(!isRejected(row.least));
        CHECK(!isRejected(row.most.value_or(row.least + 3)));
        CHECK(isRejected(row.most.value_or(row.least) + 1) == row.most.has_value());
        if (row.least > 0)
            CHECK(isRejected(row.least - 1));
    }
}

TEST_CASE("Validator.unknown_ids")
{
    // The parts after the structure check look up every id without asking whether it exists.
    auto t = TestTree {};
    auto const unknown = TypeId { 99 };
    auto const expect = [&](std::string const& message) {
        CHECK(t.messages() == Messages { message });
    };
    SECTION("the guard of an arm")
    {
        t.inFunction(t.matchOf(t.integer(),
                               { { .pattern = t.any(t.i64), .guard = ExprId { 99 }, .body = t.integer() } },
                               t.i64));
        expect("unknown expression 99");
    }
    SECTION("the body of an arm")
    {
        t.inFunction(t.matchOf(t.integer(), { { .pattern = t.any(t.i64), .body = ExprId { 99 } } }, t.i64));
        expect("unknown expression 99");
    }
    SECTION("a statement of main")
    {
        t.main({ ExprId { 99 } });
        expect("unknown expression 99");
    }
    SECTION("the body of a function")
    {
        t.tree.addBinding({
            .name = "f",
            .type = t.fun({ t.i64 }, t.i64),
            .definition = Function { .params = { TestTree::param(0, t.i64) }, .body = ExprId { 99 } },
        });
        expect("unknown expression 99");
    }
    SECTION("a child of a pattern")
    {
        auto const some = t.pattern(CasePattern { "Some" }, t.option(t.i64), { PatternId { 99 } });
        auto const none = t.add(CaseExpr { "None" }, t.option(t.i64));
        t.inFunction(t.matchOf(none, { { .pattern = some, .body = t.integer() } }, t.i64));
        expect("unknown pattern 99");
    }
    SECTION("the type of a pattern")
    {
        t.inFunction(t.matchOf(t.integer(), { { .pattern = t.any(unknown), .body = t.integer() } }, t.i64));
        expect("unknown type 99");
    }
    SECTION("a type argument")
    {
        auto const show = t.builtin("show", t.fun({ t.i64 }, t.unit), 1, { {} });
        t.inFunction(
            t.add(CallDirectExpr { .target = show, .typeArguments = { unknown } }, t.unit, { t.integer() }));
        expect("unknown type 99");
    }
    SECTION("the type of a lambda's parameter")
    {
        t.inFunction(t.add(LambdaExpr { .params = { TestTree::param(1, unknown) } },
                           t.fun({ t.i64 }, t.i64),
                           { t.integer() }));
        expect("unknown type 99");
    }
    SECTION("the type that a tryWith catches")
    {
        t.inFunction(t.add(
            TryWithExpr {
                .number = TryId { 1 },
                .catches = unknown,
                .arms = { { .pattern = t.any(t.option(t.i64)), .body = t.integer() } },
            },
            t.i64,
            { t.integer() }));
        expect("unknown type 99");
    }
    SECTION("the type of a record field")
    {
        t.tree.addTypeDecl(
            { .module = "", .name = "A", .definition = RecordDecl { { { .name = "x", .type = unknown } } } });
        expect("unknown type 99");
    }
    SECTION("the type of a case field")
    {
        t.tree.addTypeDecl({
            .module = "",
            .name = "A",
            .definition = UnionDecl { { { .name = "C", .fields = { { .name = "x", .type = unknown } } } } },
        });
        expect("unknown type 99");
    }
    SECTION("the type of a field of an imported record")
    {
        t.tree.useType({
            .module = "m",
            .name = "A",
            .definition = RecordDecl { { { .name = "x", .type = unknown } } },
        });
        expect("unknown type 99");
    }
    SECTION("the type of a used function")
    {
        t.tree.useFunction({ .target = BuiltinRef { "b" }, .type = unknown });
        expect("unknown type 99");
    }
    SECTION("the type of a value")
    {
        t.main({ t.init(t.value("a", unknown), t.integer()) });
        expect("unknown type 99");
    }
    SECTION("the type of a function's parameter")
    {
        t.tree.addBinding({
            .name = "f",
            .type = t.fun({ t.i64 }, t.i64),
            .definition = Function { .params = { TestTree::param(0, unknown) }, .body = t.integer() },
        });
        expect("unknown type 99");
    }
    SECTION("a target")
    {
        auto const missing = TopLevelRef { BindingId { 99 } };
        SECTION("called")
        {
            t.inFunction(t.tailCall(missing, t.i64, { t.integer() }));
        }
        SECTION("called partially")
        {
            t.inFunction(t.add(PartialExpr { .target = missing, .typeArguments = {} },
                               t.fun({ t.i64 }, t.i64),
                               { t.integer() }));
        }
        SECTION("as a value")
        {
            t.inFunction(t.topLevel(missing.binding, t.i64));
        }
        SECTION("assigned to")
        {
            t.inFunction(t.add(AssignExpr { missing }, t.unit, { t.integer() }));
        }
        expect("unknown binding 99");
    }
}

TEST_CASE("Validator.source_ranges")
{
    auto t = TestTree {};
    auto const messagesFor = [&](SourceRange const& range) {
        t.main({ t.tree.addExpr({ .kind = UnitExpr {}, .type = t.unit, .range = range, .children = {} }) });
        return t.messages();
    };
    auto const invalid = Messages { "unit has an invalid range" };
    CHECK_THAT(messagesFor({ .line = 1, .column = 1, .endLine = 1, .endColumn = 1 }),
               Catch::Matchers::IsEmpty());
    CHECK_THAT(messagesFor({ .line = 1, .column = 5, .endLine = 2, .endColumn = 1 }),
               Catch::Matchers::IsEmpty());
    CHECK(messagesFor({ .line = 0, .column = 1, .endLine = 1, .endColumn = 2 }) == invalid);
    CHECK(messagesFor({ .line = 1, .column = 1, .endLine = 2, .endColumn = 0 }) == invalid);

    auto const pattern = t.tree.addPattern({
        .kind = WildcardPattern {},
        .type = t.i64,
        .range = { .line = 0, .column = 1, .endLine = 1, .endColumn = 2 },
        .children = {},
    });
    t.main({ t.matchOf(t.integer(), { { .pattern = pattern, .body = t.nothing() } }, t.unit) });
    CHECK(t.messages() == Messages { "pattern wildcard has an invalid range" });
}

TEST_CASE("Validator.child_counts")
{
    checkAll({
        {
            .rule = "too few",
            .build = [](TestTree& t) { return t.add(IfExpr {}, t.unit, { t.flag() }); },
            .message = "if has 1 child, expected 3",
        },
        {
            .rule = "too many",
            .build = [](TestTree& t) { return t.add(NotExpr {}, t.boolean, { t.flag(), t.flag() }); },
            .message = "not has 2 children, expected 1",
        },
        {
            .rule = "a leaf with a child",
            .build = [](TestTree& t) { return t.add(UnitExpr {}, t.unit, { t.flag() }); },
            .message = "unit has 1 child, expected 0",
        },
        {
            .rule = "an empty block",
            .build = [](TestTree& t) { return t.add(BlockExpr {}, t.unit); },
            .message = "block has 0 children, expected at least 1",
        },
        {
            .rule = "a tuple of one",
            .build = [](TestTree& t) { return t.add(TupleExpr {}, t.i64, { t.integer() }); },
            .message = "tuple has 1 child, expected at least 2",
        },
        {
            .rule = "an indirect call without arguments",
            .build = [](TestTree& t) { return t.add(CallIndirectExpr {}, t.i64, { t.integer() }); },
            .message = "callIndirect has 1 child, expected at least 2",
        },
        {
            .rule = "a partial call without arguments",
            .build =
                [](TestTree& t) {
                    return t.add(PartialExpr { .target = BuiltinRef { "b" }, .typeArguments = {} }, t.i64);
                },
            .message = "partial has 0 children, expected at least 1",
        },
        {
            .rule = "a record with fewer values than names",
            .build = [](TestTree& t) { return t.add(RecordExpr { { "a", "b" } }, t.i64, { t.integer() }); },
            .message = "record has 1 child, expected 2",
        },
        {
            .rule = "an updated record with fewer values than names",
            .build = [](TestTree& t) { return t.add(UpdateRecordExpr { { "a" } }, t.i64, { t.integer() }); },
            .message = "updateRecord has 1 child, expected 2",
        },
        {
            .rule = "a letRec with fewer lambdas than names",
            .build =
                [](TestTree& t) {
                    return t.add(
                        LetRecExpr {
                            {
                                { .local = LocalId { 1 }, .name = "a" },
                                { .local = LocalId { 2 }, .name = "b" },
                            },
                        },
                        t.unit,
                        { t.nothing() });
                },
            .message = "letRec has 1 child, expected 2",
        },
        {
            .rule = "a match without arms",
            .build = [](TestTree& t) { return t.matchOf(t.integer(), {}, t.i64); },
            .message = "match has no arms",
        },
        {
            .rule = "a tryWith without arms",
            .build =
                [](TestTree& t) {
                    return t.add(
                        TryWithExpr { .number = TryId { 1 }, .catches = t.option(t.i64), .arms = {} },
                        t.i64,
                        { t.integer() });
                },
            .message = "tryWith has no arms",
        },
    });
}

// }}}
// {{{ every kind

TEST_CASE("Validator.accepts_every_kind_of_expression")
{
    auto t = TestTree {};
    auto const error = t.error();
    t.tree.addTypeDecl({
        .module = "",
        .name = "Point",
        .definition = RecordDecl { { { .name = "x", .type = t.i64 }, { .name = "y", .type = t.i64 } } },
    });
    t.tree.addTypeDecl({
        .module = "",
        .name = "Box",
        .parameters = 1,
        .definition =
            UnionDecl {
                {
                    { .name = "Full", .fields = { { .name = "content", .type = t.variable(0) } } },
                    { .name = "Old", .fields = { { .name = "content", .type = t.variable(0) } } },
                },
            },
    });
    auto const point = t.named("", "Point");
    auto const box = t.named("", "Box", { t.i64 });
    auto const minus = t.builtin("minus", t.fun({ t.i64, t.i64 }, t.i64), 2);
    t.tree.useModule("geo");
    t.tree.useFunction({ .target = ImportRef { .module = "geo", .name = "pi" }, .type = t.f64 });
    auto const total = t.tree.addBinding(
        { .name = "total", .type = t.i64, .generics = {}, .isMutable = true, .definition = Value {} });

    auto statements = std::vector<ExprId> { t.init(total, t.integer()) };
    auto const evaluate = [&](ExprId value) {
        statements.push_back(ignore(t, value));
    };
    auto const yes = [&] {
        return t.flag();
    };

    evaluate(t.add(FloatExpr { 1.5 }, t.f64));
    evaluate(t.add(FloatExpr { 1.5 }, t.f32));
    evaluate(t.text());
    evaluate(t.nothing());
    evaluate(t.topLevel(total, t.i64));
    evaluate(t.add(ImportExpr { .target = { .module = "geo", .name = "pi" }, .typeArguments = {} }, t.f64));
    evaluate(t.add(BuiltinExpr { .target = minus, .typeArguments = {} }, t.fun({ t.i64, t.i64 }, t.i64)));
    evaluate(t.add(
        PartialExpr { .target = minus, .typeArguments = {} }, t.fun({ t.i64 }, t.i64), { t.integer() }));
    evaluate(t.add(CallIndirectExpr {},
                   t.i64,
                   { t.lambda({ TestTree::param(0, t.i64) }, t.local(0, t.i64)), t.integer() }));
    evaluate(t.add(NegateExpr {}, t.i64, { t.integer() }, { MarkKind::Overflow }));
    evaluate(t.add(CompareExpr { CompareOp::Lt }, t.boolean, { t.text(), t.text() }));
    evaluate(t.add(AndExpr {}, t.boolean, { yes(), yes() }));
    evaluate(t.add(OrExpr {}, t.boolean, { yes(), yes() }));
    evaluate(t.add(NotExpr {}, t.boolean, { yes() }));
    evaluate(t.add(ConvertExpr {}, t.f64, { t.integer() }));
    evaluate(t.add(IndexExpr {},
                   t.i64,
                   { t.add(ListExpr {}, t.list(t.i64), { t.integer() }), t.integer("0") },
                   { MarkKind::Index }));
    evaluate(t.add(
        ArithExpr { ArithOp::Div }, t.f64, { t.add(FloatExpr { 1 }, t.f64), t.add(FloatExpr { 2 }, t.f64) }));
    evaluate(t.add(TupleExpr {}, t.tuple({ t.i64, t.str }), { t.integer(), t.text() }));
    auto const newPoint = [&] {
        return t.add(RecordExpr { { "y", "x" } }, point, { t.integer(), t.integer() });
    };
    evaluate(newPoint());
    evaluate(t.add(UpdateRecordExpr { { "x" } }, point, { newPoint(), t.integer() }));
    evaluate(t.add(FieldExpr { "x" }, t.i64, { newPoint() }));
    evaluate(t.add(FieldExpr { "content" }, t.i64, { t.add(CaseExpr { "Full" }, box, { t.integer() }) }));
    evaluate(t.add(CaseExpr { "Some" }, t.option(t.i64), { t.integer() }));
    evaluate(t.add(CaseExpr { "None" }, t.option(t.i64)));
    evaluate(t.add(CaseExpr { "Ok" }, t.result(t.i64, error), { t.integer() }));
    evaluate(t.add(CaseExpr { "Error" }, t.result(t.i64, t.str), { t.text() }));
    evaluate(t.add(CaseExpr { "::" }, t.list(t.i64), { t.integer(), t.add(ListExpr {}, t.list(t.i64)) }));
    evaluate(t.add(LazyExpr {}, t.lazy(t.i64), { t.integer() }));
    evaluate(t.add(SeqExpr {},
                   t.seq(t.i64),
                   {
                       t.block({
                           t.add(YieldExpr {}, t.unit, { t.integer() }),
                           t.add(YieldAllExpr {}, t.unit, { t.add(ListExpr {}, t.list(t.i64)) }),
                       }),
                   }));
    evaluate(t.add(
        TryWithExpr {
            .number = TryId { 1 },
            .catches = t.option(t.str),
            .arms = { { .pattern = t.any(t.option(t.str)), .body = t.integer() } },
        },
        t.i64,
        { t.add(ExitWithExpr { TryId { 1 } }, t.i64, { t.add(CaseExpr { "None" }, t.option(t.str)) }) }));
    statements.push_back(t.add(TryFinallyExpr {}, t.unit, { t.nothing(), t.nothing() }));
    statements.push_back(
        t.add(IfExpr {},
              t.unit,
              { yes(), t.nothing(), t.add(UnreachableExpr {}, t.unit, {}, { MarkKind::Unreachable }) }));
    statements.push_back(t.matchOf(t.integer(),
                                   {
                                       { .pattern = t.bind(1, t.i64), .guard = yes(), .body = t.nothing() },
                                       { .pattern = t.any(t.i64), .body = t.nothing() },
                                   },
                                   t.unit));
    statements.push_back(t.add(AssignExpr { TopLevelRef { total } }, t.unit, { t.integer() }));
    statements.push_back(t.add(WhileExpr {}, t.unit, { yes(), t.add(BreakExpr {}, t.unit) }));
    statements.push_back(t.add(ForListExpr { .local = LocalId { 2 }, .name = "x" },
                               t.unit,
                               { t.add(ListExpr {}, t.list(t.str)), ignore(t, t.local(2, t.str)) }));
    statements.push_back(t.add(ForRangeExpr { .local = LocalId { 3 }, .name = "i" },
                               t.unit,
                               { t.integer(), t.integer(), t.integer(), t.add(ContinueExpr {}, t.unit) }));
    statements.push_back(
        t.add(ForSeqExpr { .local = LocalId { 4 }, .name = "x" },
              t.unit,
              { t.add(SeqExpr {}, t.seq(t.i64), { t.nothing() }), ignore(t, t.local(4, t.i64)) }));
    auto const intRef = t.ref(t.i64);
    statements.push_back(t.block({
        t.let(5, t.add(NewRefExpr {}, intRef, { t.integer() })),
        t.add(WriteRefExpr {},
              t.unit,
              { t.local(5, intRef), t.add(ReadRefExpr {}, t.i64, { t.local(5, intRef) }) }),
    }));
    auto const recursive = t.fun({ t.i64 }, t.i64);
    auto const again =
        t.add(CallIndirectExpr { CallPosition::Tail }, t.i64, { t.local(6, recursive), t.local(7, t.i64) });
    statements.push_back(t.block({
        t.add(LetRecExpr { { { .local = LocalId { 6 }, .name = "loop" } } },
              t.unit,
              { t.lambda({ TestTree::param(7, t.i64) }, again, { LocalId { 6 } }) }),
        ignore(t, t.local(6, recursive)),
    }));
    auto stage = CommandStage {
        .runs = ExternalProgram { t.text() }, .range = TestTree::Range, .arguments = {}, .redirects = {}
    };
    auto command = CommandExpr {
        .mode = CommandMode::Print, .variables = {}, .input = {}, .stages = { std::move(stage) }
    };
    statements.push_back(ignore(t, t.add(std::move(command), t.result(t.unit, error))));
    t.main(statements);
    CHECK_THAT(t.messages(), Catch::Matchers::IsEmpty());

    // Nothing is left out: each alternative of ExprKind occurs.
    auto kinds = std::set<std::size_t> {};
    auto id = uint32_t { 0 };
    while (t.tree.contains(ExprId { id }))
        kinds.insert(t.tree.expr(ExprId { id++ }).kind.index());
    CHECK(kinds.size() == std::variant_size_v<ExprKind>);
}

// }}}
// {{{ types of nodes

TEST_CASE("Validator.literals")
{
    checkAll({
        {
            .rule = "an integer literal of another type",
            .build = [](TestTree& t) { return t.add(IntExpr { "1" }, t.f64); },
            .message = "int has type f64, expected an integer type",
        },
        {
            .rule = "an integer that does not fit",
            .build = [](TestTree& t) { return t.add(IntExpr { "256" }, t.u8); },
            .message = "256 is not a value of u8",
        },
        {
            .rule = "a negative unsigned integer",
            .build = [](TestTree& t) { return t.add(IntExpr { "-1" }, t.u8); },
            .message = "-1 is not a value of u8",
        },
        {
            .rule = "an i64 one too large",
            .build = [](TestTree& t) { return t.add(IntExpr { "9223372036854775808" }, t.i64); },
            .message = "9223372036854775808 is not a value of i64",
        },
        {
            .rule = "leading zeros",
            .build = [](TestTree& t) { return t.add(IntExpr { "007" }, t.i64); },
            .message = "'007' is not a written integer",
        },
        {
            .rule = "no digits",
            .build = [](TestTree& t) { return t.add(IntExpr { "-" }, t.bigint); },
            .message = "'-' is not a written integer",
        },
        {
            .rule = "a float literal of another type",
            .build = [](TestTree& t) { return t.add(FloatExpr { 1 }, t.i64); },
            .message = "float has type i64, expected f32 or f64",
        },
        {
            .rule = "a float that an f32 cannot hold",
            .build = [](TestTree& t) { return t.add(FloatExpr { 0.1 }, t.f32); },
            .message = "0.1 is not a value of f32",
        },
        {
            .rule = "string",
            .build = [](TestTree& t) { return t.add(StringExpr { "a" }, t.i64); },
            .message = "string has type i64, expected str",
        },
        {
            .rule = "bool",
            .build = [](TestTree& t) { return t.add(BoolExpr { true }, t.i64); },
            .message = "bool has type i64, expected bool",
        },
        {
            .rule = "unit",
            .build = [](TestTree& t) { return t.add(UnitExpr {}, t.i64); },
            .message = "unit has type i64, expected unit",
        },
    });

    auto t = TestTree {};
    t.main({
        ignore(t, t.add(IntExpr { "-9223372036854775808" }, t.i64)),
        ignore(t, t.add(IntExpr { "18446744073709551615" }, t.primitive(Primitive::U64))),
        ignore(t, t.add(IntExpr { "-128" }, t.primitive(Primitive::I8))),
        ignore(t, t.add(IntExpr { "-123456789012345678901234567890" }, t.bigint)),
    });
    CHECK_THAT(t.messages(), Catch::Matchers::IsEmpty());
}

TEST_CASE("Validator.written_integers")
{
    // A bigint has no limit, so only the way it is written can be wrong.
    auto t = TestTree {};
    auto const messagesFor = [&](std::string const& text) {
        t.main({ ignore(t, t.add(IntExpr { text }, t.bigint)) });
        return t.messages();
    };
    CHECK_THAT(messagesFor("0"), Catch::Matchers::IsEmpty());
    CHECK_THAT(messagesFor("-123456789012345678901234567890"), Catch::Matchers::IsEmpty());
    for (auto const* const text: { "", "-", "-0", "007", "+1", "1/2", "1:2", "1 " })
        CHECK(messagesFor(text) == Messages { std::format("'{}' is not a written integer", text) });
}

TEST_CASE("Validator.values_of_f32_and_f64")
{
    auto t = TestTree {};
    auto const messagesFor = [&](double value, TypeId type) {
        t.main({ ignore(t, t.add(FloatExpr { value }, type)) });
        return t.messages();
    };
    constexpr auto Largest = static_cast<double>(std::numeric_limits<float>::max());
    CHECK_THAT(messagesFor(0.1, t.f64), Catch::Matchers::IsEmpty());
    CHECK(messagesFor(0.1, t.f32) == Messages { "0.1 is not a value of f32" });
    CHECK_THAT(messagesFor(Largest, t.f32), Catch::Matchers::IsEmpty());
    CHECK(messagesFor(Largest * 2, t.f32).size() == 1);
    CHECK_THAT(messagesFor(std::numeric_limits<double>::infinity(), t.f32), Catch::Matchers::IsEmpty());
    CHECK_THAT(messagesFor(std::numeric_limits<double>::quiet_NaN(), t.f32), Catch::Matchers::IsEmpty());
}

TEST_CASE("Validator.very_long_types_are_cut_off_in_messages")
{
    auto t = TestTree {};
    auto type = t.i64;
    for ([[maybe_unused]] auto const depth: std::views::iota(0, 100))
        type = t.list(type);
    t.inFunction(t.add(StringExpr { "a" }, type));
    auto const messages = t.messages();
    REQUIRE(messages.size() == 1);
    CHECK_THAT(messages.front(), ContainsSubstring("...") && ContainsSubstring("expected str"));
    CHECK(messages.front().size() < 300);
}

TEST_CASE("Validator.operators")
{
    checkAll({
        {
            .rule = "arith with different operands",
            .build =
                [](TestTree& t) {
                    return t.add(ArithExpr { ArithOp::Add },
                                 t.i64,
                                 { t.integer(), t.add(IntExpr { "1" }, t.u8) },
                                 { MarkKind::Overflow });
                },
            .message = "operands have different types: i64 and u8",
        },
        {
            .rule = "arith with another result",
            .build =
                [](TestTree& t) {
                    return t.add(ArithExpr { ArithOp::Add }, t.f64, { t.integer(), t.integer() });
                },
            .message = "arith has type f64, expected i64",
        },
        {
            .rule = "arith on strings",
            .build =
                [](TestTree& t) { return t.add(ArithExpr { ArithOp::Add }, t.str, { t.text(), t.text() }); },
            .message = "arith has type str, expected a number type",
        },
        {
            .rule = "negate on bool",
            .build = [](TestTree& t) { return t.add(NegateExpr {}, t.boolean, { t.flag() }); },
            .message = "negate has type bool, expected a number type",
        },
        {
            .rule = "negate with another result",
            .build = [](TestTree& t) { return t.add(NegateExpr {}, t.f64, { t.integer() }); },
            .message = "child 1 of negate has type i64, expected f64",
        },
        {
            .rule = "compare with different operands",
            .build =
                [](TestTree& t) {
                    return t.add(CompareExpr { CompareOp::Eq }, t.boolean, { t.integer(), t.text() });
                },
            .message = "operands have different types: i64 and str",
        },
        {
            .rule = "compare giving a number",
            .build =
                [](TestTree& t) {
                    return t.add(CompareExpr { CompareOp::Eq }, t.i64, { t.integer(), t.integer() });
                },
            .message = "compare has type i64, expected bool",
        },
        {
            .rule = "ordering bools",
            .build =
                [](TestTree& t) {
                    return t.add(CompareExpr { CompareOp::Lt }, t.boolean, { t.flag(), t.flag() });
                },
            .message = "bool is not ordered",
        },
        {
            .rule = "ordering a container of ordered values",
            .build =
                [](TestTree& t) {
                    return t.add(CompareExpr { CompareOp::Ge },
                                 t.boolean,
                                 { t.add(ListExpr {}, t.list(t.i64)), t.add(ListExpr {}, t.list(t.i64)) });
                },
            .message = "(list i64) is not ordered",
        },
        {
            .rule = "equality of functions inside a list",
            .build =
                [](TestTree& t) {
                    auto const type = t.list(t.fun({ t.i64 }, t.i64));
                    return t.add(CompareExpr { CompareOp::Ne },
                                 t.boolean,
                                 { t.add(ListExpr {}, type), t.add(ListExpr {}, type) });
                },
            .message = "(list (fun i64 i64)) is not comparable",
        },
        {
            .rule = "and",
            .build = [](TestTree& t) { return t.add(AndExpr {}, t.boolean, { t.flag(), t.integer() }); },
            .message = "child 2 of and has type i64, expected bool",
        },
        {
            .rule = "or",
            .build = [](TestTree& t) { return t.add(OrExpr {}, t.boolean, { t.integer(), t.flag() }); },
            .message = "child 1 of or has type i64, expected bool",
        },
        {
            .rule = "not",
            .build = [](TestTree& t) { return t.add(NotExpr {}, t.i64, { t.flag() }); },
            .message = "not has type i64, expected bool",
        },
        {
            .rule = "converting from bool",
            .build = [](TestTree& t) { return t.add(ConvertExpr {}, t.i64, { t.flag() }); },
            .message = "child 1 of convert has type bool, expected a number type",
        },
        {
            .rule = "converting to str",
            .build = [](TestTree& t) { return t.add(ConvertExpr {}, t.str, { t.integer() }); },
            .message = "convert has type str, expected a number type",
        },
    });
}

TEST_CASE("Validator.data")
{
    checkAll({
        {
            .rule = "index into something else",
            .build =
                [](TestTree& t) {
                    return t.add(IndexExpr {}, t.i64, { t.text(), t.integer() }, { MarkKind::Index });
                },
            .message = "child 1 of index has type str, expected a list",
        },
        {
            .rule = "index with another element type",
            .build =
                [](TestTree& t) {
                    return t.add(IndexExpr {},
                                 t.str,
                                 { t.add(ListExpr {}, t.list(t.i64)), t.integer() },
                                 { MarkKind::Index });
                },
            .message = "index has type str, expected i64",
        },
        {
            .rule = "index by a u8",
            .build =
                [](TestTree& t) {
                    return t.add(IndexExpr {},
                                 t.i64,
                                 { t.add(ListExpr {}, t.list(t.i64)), t.add(IntExpr { "1" }, t.u8) },
                                 { MarkKind::Index });
                },
            .message = "child 2 of index has type u8, expected i64",
        },
        {
            .rule = "newRef",
            .build = [](TestTree& t) { return t.add(NewRefExpr {}, t.ref(t.str), { t.integer() }); },
            .message = "child 1 of newRef has type i64, expected str",
        },
        {
            .rule = "newRef giving something else",
            .build = [](TestTree& t) { return t.add(NewRefExpr {}, t.i64, { t.integer() }); },
            .message = "newRef has type i64, expected a ref",
        },
        {
            .rule = "readRef",
            .build = [](TestTree& t) { return t.add(ReadRefExpr {}, t.i64, { t.integer() }); },
            .message = "child 1 of readRef has type i64, expected a ref",
        },
        {
            .rule = "readRef with another type",
            .build =
                [](TestTree& t) {
                    return t.add(
                        ReadRefExpr {}, t.str, { t.add(NewRefExpr {}, t.ref(t.i64), { t.integer() }) });
                },
            .message = "readRef has type str, expected i64",
        },
        {
            .rule = "writeRef",
            .build =
                [](TestTree& t) {
                    return t.add(WriteRefExpr {},
                                 t.unit,
                                 { t.add(NewRefExpr {}, t.ref(t.i64), { t.integer() }), t.text() });
                },
            .message = "child 2 of writeRef has type str, expected i64",
        },
        {
            .rule = "tuple",
            .build =
                [](TestTree& t) {
                    return t.add(TupleExpr {}, t.tuple({ t.i64, t.i64 }), { t.integer(), t.text() });
                },
            .message = "child 2 of tuple has type str, expected i64",
        },
        {
            .rule = "tuple with another number of elements",
            .build =
                [](TestTree& t) {
                    return t.add(
                        TupleExpr {}, t.tuple({ t.i64, t.i64 }), { t.integer(), t.integer(), t.integer() });
                },
            .message = "tuple has 3 children, expected 2",
        },
        {
            .rule = "tuple of another type",
            .build = [](TestTree& t) { return t.add(TupleExpr {}, t.i64, { t.integer(), t.integer() }); },
            .message = "tuple has type i64, expected a tuple",
        },
        {
            .rule = "list",
            .build = [](TestTree& t) { return t.add(ListExpr {}, t.list(t.i64), { t.integer(), t.text() }); },
            .message = "child 2 of list has type str, expected i64",
        },
        {
            .rule = "record of another type",
            .build = [](TestTree& t) { return t.add(RecordExpr {}, t.i64); },
            .message = "record has type i64, expected a record",
        },
        {
            .rule = "case of another type",
            .build = [](TestTree& t) { return t.add(CaseExpr { "Some" }, t.i64, { t.integer() }); },
            .message = "type i64 has no case 'Some'",
        },
        {
            .rule = "case that the type does not have",
            .build = [](TestTree& t) { return t.add(CaseExpr { "Ok" }, t.option(t.i64), { t.integer() }); },
            .message = "type (option i64) has no case 'Ok'",
        },
        {
            .rule = "case with too many fields",
            .build = [](TestTree& t) { return t.add(CaseExpr { "None" }, t.option(t.i64), { t.integer() }); },
            .message = "case has 1 child, expected 0",
        },
        {
            .rule = "case with another field type",
            .build = [](TestTree& t) { return t.add(CaseExpr { "Some" }, t.option(t.i64), { t.text() }); },
            .message = "child 1 of case has type str, expected i64",
        },
        {
            .rule = "cons with another tail",
            .build =
                [](TestTree& t) {
                    return t.add(CaseExpr { "::" }, t.list(t.i64), { t.integer(), t.integer() });
                },
            .message = "child 2 of case has type i64, expected (list i64)",
        },
        {
            .rule = "field of a number",
            .build = [](TestTree& t) { return t.add(FieldExpr { "x" }, t.i64, { t.integer() }); },
            .message = "type i64 has no field 'x'",
        },
        {
            .rule = "lazy",
            .build = [](TestTree& t) { return t.add(LazyExpr {}, t.lazy(t.str), { t.integer() }); },
            .message = "child 1 of lazy has type i64, expected str",
        },
        {
            .rule = "seq",
            .build = [](TestTree& t) { return t.add(SeqExpr {}, t.seq(t.str), { t.integer() }); },
            .message = "child 1 of seq has type i64, expected unit",
        },
        {
            .rule = "seq of another type",
            .build = [](TestTree& t) { return t.add(SeqExpr {}, t.i64, { t.nothing() }); },
            .message = "seq has type i64, expected a seq",
        },
    });
}

TEST_CASE("Validator.records_and_unions")
{
    auto t = TestTree {};
    auto const variable = t.variable(0);
    t.tree.addTypeDecl({
        .module = "",
        .name = "Pair",
        .parameters = 1,
        .definition =
            RecordDecl {
                {
                    { .name = "first", .type = variable },
                    { .name = "rest", .type = t.list(variable) },
                },
            },
    });
    t.tree.addTypeDecl({
        .module = "",
        .name = "Shape",
        .definition =
            UnionDecl {
                {
                    {
                        .name = "Circle",
                        .fields = { { .name = "size", .type = t.f64 }, { .name = "r", .type = t.f64 } },
                    },
                    {
                        .name = "Square",
                        .fields = { { .name = "size", .type = t.f64 }, { .name = "r", .type = t.i64 } },
                    },
                },
            },
    });
    auto const pair = t.named("", "Pair", { t.i64 });
    auto const shape = t.named("", "Shape");
    auto const numbers = [&] {
        return t.add(ListExpr {}, t.list(t.i64));
    };
    auto const real = [&] {
        return t.add(FloatExpr { 1 }, t.f64);
    };
    auto const circle = [&] {
        return t.add(CaseExpr { "Circle" }, shape, { real(), real() });
    };
    auto const expect = [&](ExprId body, Messages const& messages) {
        t.inFunction(body);
        CHECK(t.messages() == messages);
    };

    SECTION("fields in any order are fine")
    {
        expect(t.add(RecordExpr { { "rest", "first" } }, pair, { numbers(), t.integer() }), {});
    }
    SECTION("a field type follows from the type arguments")
    {
        expect(t.add(RecordExpr { { "first", "rest" } },
                     pair,
                     { t.integer(), t.add(ListExpr {}, t.list(t.str)) }),
               { "child 2 of record has type (list str), expected (list (var 0))" });
    }
    SECTION("a missing field")
    {
        expect(t.add(RecordExpr { { "first" } }, pair, { t.integer() }), { "field 'rest' has no value" });
    }
    SECTION("a repeated field")
    {
        expect(
            t.add(RecordExpr { { "first", "rest", "first" } }, pair, { t.integer(), numbers(), t.integer() }),
            { "field 'first' is named twice" });
    }
    SECTION("an unknown field")
    {
        expect(
            t.add(RecordExpr { { "first", "rest", "last" } }, pair, { t.integer(), numbers(), t.integer() }),
            { "type (Pair i64) has no field 'last'" });
    }
    SECTION("an update of a record of another type")
    {
        expect(t.add(UpdateRecordExpr { { "first" } }, pair, { t.integer(), t.integer() }),
               { "child 1 of updateRecord has type i64, expected (Pair i64)" });
    }
    SECTION("an update of an unknown field")
    {
        auto const record = t.add(RecordExpr { { "first", "rest" } }, pair, { t.integer(), numbers() });
        expect(t.add(UpdateRecordExpr { { "last" } }, pair, { record, t.integer() }),
               { "type (Pair i64) has no field 'last'" });
    }
    SECTION("a field that every case has")
    {
        expect(t.add(FieldExpr { "size" }, t.f64, { circle() }), {});
    }
    SECTION("a field with another type")
    {
        expect(t.add(FieldExpr { "size" }, t.i64, { circle() }), { "field has type i64, expected f64" });
    }
    SECTION("a field that has different types in the cases")
    {
        expect(t.add(FieldExpr { "r" }, t.f64, { circle() }), { "type Shape has no field 'r'" });
    }
    SECTION("a case that the union does not have")
    {
        expect(t.add(CaseExpr { "Line" }, shape), { "type Shape has no case 'Line'" });
    }
    SECTION("a case with too few fields")
    {
        expect(t.add(CaseExpr { "Circle" }, shape, { real() }), { "case has 1 child, expected 2" });
    }
    SECTION("a record built from a union")
    {
        expect(t.add(RecordExpr {}, shape), { "record has type Shape, expected a record" });
    }
}

TEST_CASE("Validator.only_built_ins_make_a_DateTime")
{
    auto t = TestTree {};
    auto const time = t.dateTime();
    auto const now = t.builtin("now", t.fun({ t.unit }, time), 1);
    auto const messagesOf = [&](ExprId value) {
        t.main({ ignore(t, value) });
        return t.messages();
    };

    SECTION("a record")
    {
        auto const fields =
            std::vector<std::string> { "year", "month", "day", "hour", "minute", "second", "epoch" };
        auto values = std::vector<ExprId> {};
        for ([[maybe_unused]] auto const& field: fields)
            values.push_back(t.integer());
        CHECK(messagesOf(t.add(RecordExpr { fields }, time, values))
              == Messages { "record makes a DateTime, which only built-ins can do" });
    }
    SECTION("an updated record")
    {
        auto const old = t.call(now, time, { t.nothing() });
        CHECK(messagesOf(t.add(UpdateRecordExpr { { "year" } }, time, { old, t.integer() }))
              == Messages { "updateRecord makes a DateTime, which only built-ins can do" });
    }
    SECTION("a field can be read")
    {
        auto const old = t.call(now, time, { t.nothing() });
        CHECK(messagesOf(t.add(FieldExpr { "year" }, t.i64, { old })).empty());
    }
    SECTION("a Size can be made")
    {
        CHECK(messagesOf(t.add(RecordExpr { { "bytes" } }, t.size(), { t.integer() })).empty());
    }
    SECTION("a type of the file with the same name")
    {
        t.tree.addTypeDecl({
            .module = "",
            .name = "DateTime",
            .definition = RecordDecl { { { .name = "year", .type = t.i64 } } },
        });
        auto const own = t.named("", "DateTime");
        CHECK(messagesOf(t.add(RecordExpr { { "year" } }, own, { t.integer() })).empty());
    }
}

TEST_CASE("Validator.statements_and_choices")
{
    checkAll({
        {
            .rule = "a statement of a block that is not unit",
            .build = [](TestTree& t) { return t.block({ t.integer(), t.integer() }); },
            .message = "child 1 of block has type i64, expected unit",
        },
        {
            .rule = "a block with another type than its last child",
            .build = [](TestTree& t) { return t.add(BlockExpr {}, t.str, { t.integer() }); },
            .message = "child 1 of block has type i64, expected str",
        },
        {
            .rule = "let with a type",
            .build =
                [](TestTree& t) {
                    return t.block(
                        { t.add(LetExpr { .local = LocalId { 1 }, .name = "v" }, t.i64, { t.integer() }) });
                },
            .message = "let has type i64, expected unit",
        },
        {
            .rule = "if on a number",
            .build =
                [](TestTree& t) {
                    return t.add(IfExpr {}, t.i64, { t.integer(), t.integer(), t.integer() });
                },
            .message = "child 1 of if has type i64, expected bool",
        },
        {
            .rule = "if with different branches",
            .build = [](TestTree& t) { return t.add(IfExpr {}, t.i64, { t.flag(), t.integer(), t.text() }); },
            .message = "branches have different types: i64 and str",
        },
        {
            .rule = "if with another type than its branches",
            .build =
                [](TestTree& t) { return t.add(IfExpr {}, t.str, { t.flag(), t.integer(), t.integer() }); },
            .message = "if has type str, expected i64",
        },
        {
            .rule = "match with another arm",
            .build =
                [](TestTree& t) {
                    return t.matchOf(t.integer(),
                                     {
                                         { .pattern = t.any(t.i64), .body = t.integer() },
                                         { .pattern = t.any(t.i64), .body = t.text() },
                                     },
                                     t.i64);
                },
            .message = "the body of arm 2 of match has type str, expected i64",
        },
        {
            .rule = "a guard that is a number",
            .build =
                [](TestTree& t) {
                    return t.matchOf(
                        t.integer(),
                        { { .pattern = t.any(t.i64), .guard = t.integer(), .body = t.integer() } },
                        t.i64);
                },
            .message = "the guard of arm 1 of match has type i64, expected bool",
        },
        {
            .rule = "while",
            .build = [](TestTree& t) { return t.add(WhileExpr {}, t.unit, { t.flag(), t.integer() }); },
            .message = "child 2 of while has type i64, expected unit",
        },
        {
            .rule = "while on a number",
            .build = [](TestTree& t) { return t.add(WhileExpr {}, t.unit, { t.integer(), t.nothing() }); },
            .message = "child 1 of while has type i64, expected bool",
        },
        {
            .rule = "forList over a string",
            .build =
                [](TestTree& t) {
                    return t.add(ForListExpr { .local = LocalId { 1 }, .name = "x" },
                                 t.unit,
                                 { t.text(), t.nothing() });
                },
            .message = "child 1 of forList has type str, expected a list",
        },
        {
            .rule = "forSeq over a list",
            .build =
                [](TestTree& t) {
                    return t.add(ForSeqExpr { .local = LocalId { 1 }, .name = "x" },
                                 t.unit,
                                 { t.add(ListExpr {}, t.list(t.i64)), t.nothing() });
                },
            .message = "child 1 of forSeq has type (list i64), expected a seq",
        },
        {
            .rule = "forRange over floats",
            .build =
                [](TestTree& t) {
                    auto const one = [&] {
                        return t.add(FloatExpr { 1 }, t.f64);
                    };
                    return t.add(ForRangeExpr { .local = LocalId { 1 }, .name = "i" },
                                 t.unit,
                                 { one(), one(), one(), t.nothing() });
                },
            .message = "child 1 of forRange has type f64, expected an integer type",
        },
        {
            .rule = "forRange over bigint",
            .build =
                [](TestTree& t) {
                    auto const one = [&] {
                        return t.add(IntExpr { "1" }, t.bigint);
                    };
                    return t.add(ForRangeExpr { .local = LocalId { 1 }, .name = "i" },
                                 t.unit,
                                 { one(), one(), one(), t.nothing() });
                },
            .message = "child 1 of forRange has type bigint, expected an integer type",
        },
        {
            .rule = "forRange with different types",
            .build =
                [](TestTree& t) {
                    return t.add(ForRangeExpr { .local = LocalId { 1 }, .name = "i" },
                                 t.unit,
                                 { t.integer(), t.integer(), t.add(IntExpr { "1" }, t.u8), t.nothing() });
                },
            .message = "child 3 of forRange has type u8, expected i64",
        },
        {
            .rule = "tryWith with another body",
            .build =
                [](TestTree& t) {
                    return t.add(
                        TryWithExpr {
                            .number = TryId { 1 },
                            .catches = t.option(t.i64),
                            .arms = { { .pattern = t.any(t.option(t.i64)), .body = t.integer() } },
                        },
                        t.i64,
                        { t.text() });
                },
            .message = "child 1 of tryWith has type str, expected i64",
        },
        {
            .rule = "tryWith that catches a number",
            .build =
                [](TestTree& t) {
                    return t.add(
                        TryWithExpr {
                            .number = TryId { 1 },
                            .catches = t.i64,
                            .arms = { { .pattern = t.any(t.i64), .body = t.integer() } },
                        },
                        t.i64,
                        { t.integer() });
                },
            .message = "tryWith catches i64, expected an option or a result",
        },
        {
            .rule = "tryFinally",
            .build =
                [](TestTree& t) { return t.add(TryFinallyExpr {}, t.i64, { t.integer(), t.integer() }); },
            .message = "child 2 of tryFinally has type i64, expected unit",
        },
    });
}

// }}}
// {{{ calls

TEST_CASE("Validator.types_of_statements_and_loops")
{
    static auto const none = [](TestTree& t) {
        return t.add(CaseExpr { "None" }, t.option(t.i64));
    };
    static auto const numbers = [](TestTree& t) {
        return t.add(ListExpr {}, t.list(t.i64));
    };
    static auto const variable = [](TestTree& t, ExprId value) {
        return t.add(LetExpr { .local = LocalId { 1 }, .name = "m", .isMutable = true }, t.unit, { value });
    };
    checkAll({
        {
            .rule = "a letRec",
            .build =
                [](TestTree& t) {
                    return t.block({
                        t.add(LetRecExpr { { { .local = LocalId { 1 }, .name = "g" } } },
                              t.i64,
                              { t.lambda({ TestTree::param(2, t.i64) }, t.local(2, t.i64)) }),
                    });
                },
            .message = "letRec has type i64, expected unit",
        },
        {
            .rule = "an assignment",
            .build =
                [](TestTree& t) {
                    return t.block({
                        variable(t, t.integer()),
                        t.add(AssignExpr { LocalRef { LocalId { 1 } } }, t.i64, { t.integer() }),
                    });
                },
            .message = "assign has type i64, expected unit",
        },
        {
            .rule = "writeRef",
            .build =
                [](TestTree& t) {
                    auto const cell = t.add(NewRefExpr {}, t.ref(t.i64), { t.integer() });
                    return t.add(WriteRefExpr {}, t.i64, { cell, t.integer() });
                },
            .message = "writeRef has type i64, expected unit",
        },
        {
            .rule = "a while loop",
            .build = [](TestTree& t) { return t.add(WhileExpr {}, t.i64, { t.flag(), t.nothing() }); },
            .message = "while has type i64, expected unit",
        },
        {
            .rule = "the body of a while loop",
            .build = [](TestTree& t) { return t.add(WhileExpr {}, t.unit, { t.flag(), t.integer() }); },
            .message = "child 2 of while has type i64, expected unit",
        },
        {
            .rule = "the body of a loop over a list",
            .build =
                [](TestTree& t) {
                    return t.add(ForListExpr { .local = LocalId { 1 }, .name = "x" },
                                 t.unit,
                                 { numbers(t), t.integer() });
                },
            .message = "child 2 of forList has type i64, expected unit",
        },
        {
            .rule = "the body of a loop over a seq",
            .build =
                [](TestTree& t) {
                    return t.add(ForSeqExpr { .local = LocalId { 1 }, .name = "x" },
                                 t.unit,
                                 { t.add(SeqExpr {}, t.seq(t.i64), { t.nothing() }), t.integer() });
                },
            .message = "child 2 of forSeq has type i64, expected unit",
        },
        {
            .rule = "the body of a loop over a range",
            .build =
                [](TestTree& t) {
                    return t.add(ForRangeExpr { .local = LocalId { 1 }, .name = "i" },
                                 t.unit,
                                 { t.integer(), t.integer(), t.integer(), t.integer() });
                },
            .message = "child 4 of forRange has type i64, expected unit",
        },
        {
            .rule = "the step of a range",
            .build =
                [](TestTree& t) {
                    return t.add(ForRangeExpr { .local = LocalId { 1 }, .name = "i" },
                                 t.unit,
                                 { t.integer(), t.add(IntExpr { "1" }, t.u8), t.integer(), t.nothing() });
                },
            .message = "child 2 of forRange has type u8, expected i64",
        },
        {
            .rule = "the end of a range",
            .build =
                [](TestTree& t) {
                    return t.add(ForRangeExpr { .local = LocalId { 1 }, .name = "i" },
                                 t.unit,
                                 { t.integer(), t.integer(), t.add(IntExpr { "1" }, t.u8), t.nothing() });
                },
            .message = "child 3 of forRange has type u8, expected i64",
        },
        {
            .rule = "the body of a tryWith",
            .build =
                [](TestTree& t) {
                    return t.add(
                        TryWithExpr {
                            .number = TryId { 1 },
                            .catches = t.option(t.i64),
                            .arms = { { .pattern = t.any(t.option(t.i64)), .body = t.integer() } },
                        },
                        t.i64,
                        { t.text() });
                },
            .message = "child 1 of tryWith has type str, expected i64",
        },
        {
            .rule = "a handler of a tryWith",
            .build =
                [](TestTree& t) {
                    return t.add(
                        TryWithExpr {
                            .number = TryId { 1 },
                            .catches = t.option(t.i64),
                            .arms = { { .pattern = t.any(t.option(t.i64)), .body = t.text() } },
                        },
                        t.i64,
                        { t.integer() });
                },
            .message = "the body of arm 1 of tryWith has type str, expected i64",
        },
        {
            .rule = "the body of a tryFinally",
            .build = [](TestTree& t) { return t.add(TryFinallyExpr {}, t.i64, { t.text(), t.nothing() }); },
            .message = "child 1 of tryFinally has type str, expected i64",
        },
        {
            .rule = "an updated value that is no record",
            .build =
                [](TestTree& t) {
                    return t.add(UpdateRecordExpr { { "x" } }, t.i64, { t.integer(), t.integer() });
                },
            .message = "updateRecord has type i64, expected a record",
        },
        {
            .rule = "a type that only an inner expression has",
            .build =
                [](TestTree& t) {
                    return t.block(
                        { t.let(1, t.add(ListExpr {}, t.list(t.named("geo", "Ghost")))), none(t) });
                },
            .message = "type 'geo.Ghost' is not listed in uses",
        },
    });
}

TEST_CASE("Validator.types_of_top_level_statements")
{
    auto t = TestTree {};
    auto const a = t.tree.addBinding(
        { .name = "a", .type = t.i64, .generics = {}, .isMutable = true, .definition = Value {} });
    auto const expect = [&](std::vector<ExprId> const& statements, Messages const& messages) {
        t.inFunction(t.integer());
        t.main(statements);
        CHECK(t.messages() == messages);
    };
    SECTION("initTopLevel")
    {
        expect({ ignore(t, t.add(InitTopLevelExpr { a }, t.i64, { t.integer() })) },
               { "initTopLevel has type i64, expected unit" });
    }
    SECTION("an assignment")
    {
        expect(
            {
                t.init(a, t.integer()),
                ignore(t, t.add(AssignExpr { TopLevelRef { a } }, t.i64, { t.integer() })),
            },
            { "assign has type i64, expected unit" });
    }
    SECTION("a value of another type")
    {
        expect({ t.init(a, t.integer()), t.add(AssignExpr { TopLevelRef { a } }, t.unit, { t.text() }) },
               { "child 1 of assign has type str, expected i64" });
    }
}

TEST_CASE("Validator.accepts_other_types_in_ranges_and_handlers")
{
    auto t = TestTree {};
    auto const small = [&] {
        return t.add(IntExpr { "1" }, t.u8);
    };
    auto const failed = t.result(t.i64, t.str);
    t.main({
        t.add(ForRangeExpr { .local = LocalId { 1 }, .name = "i" },
              t.unit,
              { small(), small(), small(), ignore(t, t.local(1, t.u8)) }),
        t.add(
            TryWithExpr {
                .number = TryId { 1 },
                .catches = failed,
                .arms = { { .pattern = t.any(failed), .body = t.nothing() } },
            },
            t.unit,
            { t.nothing() }),
    });
    CHECK_THAT(t.messages(), Catch::Matchers::IsEmpty());
}

TEST_CASE("Validator.generic_types_are_compared_part_by_part")
{
    // The built-in takes a type written with a variable; the call gives i64 for it.
    struct Case
    {
        std::string rule;
        std::function<TypeId(TestTree&, TypeId)>
            parameter;                             ///< The parameter's type, with a type for `(var 0)`.
        std::function<TypeId(TestTree&)> argument; ///< The type of the argument.
        bool isValid {};
    };

    static auto const box = [](TestTree& t, std::string module, std::string name, TypeId content) {
        return t.named(std::move(module), std::move(name), { content });
    };
    auto const boxOf = [](TestTree& t, TypeId content) {
        return box(t, "m", "Box", content);
    };
    auto const pairOf = [](TestTree& t, TypeId content) {
        return t.tuple({ content, t.str });
    };
    auto const cases = std::vector<Case> {
        {
            .rule = "the same type",
            .parameter = boxOf,
            .argument = [](TestTree& t) { return box(t, "m", "Box", t.i64); },
            .isValid = true,
        },
        {
            .rule = "another argument",
            .parameter = boxOf,
            .argument = [](TestTree& t) { return box(t, "m", "Box", t.str); },
            .isValid = false,
        },
        {
            .rule = "another module",
            .parameter = boxOf,
            .argument = [](TestTree& t) { return box(t, "n", "Box", t.i64); },
            .isValid = false,
        },
        {
            .rule = "another name",
            .parameter = boxOf,
            .argument = [](TestTree& t) { return box(t, "m", "Bag", t.i64); },
            .isValid = false,
        },
        {
            .rule = "another kind",
            .parameter = boxOf,
            .argument = [](TestTree& t) { return t.list(t.i64); },
            .isValid = false,
        },
        {
            .rule = "the same tuple",
            .parameter = pairOf,
            .argument = [](TestTree& t) { return t.tuple({ t.i64, t.str }); },
            .isValid = true,
        },
        {
            .rule = "a longer tuple",
            .parameter = pairOf,
            .argument = [](TestTree& t) { return t.tuple({ t.i64, t.str, t.str }); },
            .isValid = false,
        },
        {
            .rule = "an option for a list",
            .parameter = [](TestTree& t, TypeId content) { return t.list(content); },
            .argument = [](TestTree& t) { return t.option(t.i64); },
            .isValid = false,
        },
    };
    for (auto const& tested: cases)
    {
        INFO(tested.rule);
        auto t = TestTree {};
        for (auto const& [module, name]: { std::pair { "m", "Box" }, { "n", "Box" }, { "m", "Bag" } })
            t.tree.useType({ .module = module, .name = name, .parameters = 1, .definition = OpaqueDecl {} });
        auto const take = t.builtin("take", t.fun({ tested.parameter(t, t.variable(0)) }, t.unit), 1, { {} });
        auto const argument = tested.argument(t);
        auto const call = t.add(
            CallDirectExpr { .target = take, .typeArguments = { t.i64 }, .position = CallPosition::Tail },
            t.unit,
            { t.local(0, argument) });
        t.function("f", { TestTree::param(0, argument) }, call);
        CHECK(t.messages().empty() == tested.isValid);
    }
}

TEST_CASE("Validator.a_wrong_declaration_does_not_break_its_uses")
{
    auto t = TestTree {};
    SECTION("a variable beyond the generics")
    {
        auto const show = t.builtin("show", t.fun({ t.variable(1) }, t.unit), 1, { {} });
        t.main({
            t.add(CallDirectExpr { .target = show, .typeArguments = { t.i64 } }, t.unit, { t.integer() }),
        });
        CHECK(t.messages()
              == Messages { "'show' uses type variable 1, but has 1 type parameter",
                            "child 1 of callDirect has type i64, expected (var 1)" });
    }
    SECTION("more parameters than the type has")
    {
        auto const show = t.builtin("show", t.fun({ t.i64 }, t.unit), 2);
        t.main({ t.call(show, t.unit, { t.integer(), t.integer() }) });
        CHECK(t.messages() == Messages { "'show' has type (fun i64 unit), which does not take 2 arguments" });
    }
    SECTION("a comparison of variables that nothing declares")
    {
        auto const x = t.variable(0);
        auto const equal = t.add(CompareExpr { CompareOp::Eq }, t.boolean, { t.local(0, x), t.local(0, x) });
        t.function("f", { TestTree::param(0, x) }, equal);
        const auto* const unknown = "local uses type variable 0, but there are 0 here";
        CHECK(t.messages()
              == Messages { "'f' uses type variable 0, but has 0 type parameters", unknown, unknown });
    }
}

TEST_CASE("Validator.partial_calls")
{
    auto t = TestTree {};
    auto const minus = t.builtin("minus", t.fun({ t.i64, t.i64 }, t.i64), 2);
    auto const partial = [&](Target target, ExprId argument) {
        t.main({
            ignore(t,
                   t.add(PartialExpr { .target = std::move(target), .typeArguments = {} },
                         t.fun({ t.i64 }, t.i64),
                         { argument })),
        });
        return t.messages();
    };
    CHECK_THAT(partial(minus, t.integer()), Catch::Matchers::IsEmpty());
    CHECK(partial(minus, t.text()) == Messages { "child 1 of partial has type str, expected i64" });
    CHECK(partial(BuiltinRef { "ghost" }, t.integer()) == Messages { "'ghost' is not listed in uses" });
}

TEST_CASE("Validator.fields_that_a_type_does_not_have")
{
    auto t = TestTree {};
    auto const expect = [&](decltype(TypeDecl::definition) definition, std::string name) {
        t.tree.addTypeDecl({ .module = "", .name = "A", .definition = std::move(definition) });
        auto const type = t.named("", "A");
        auto const message = Messages { std::format("type A has no field '{}'", name) };
        t.function("f",
                   { TestTree::param(0, type) },
                   t.add(FieldExpr { std::move(name) }, t.i64, { t.local(0, type) }));
        CHECK(t.messages() == message);
    };
    SECTION("an opaque type")
    {
        expect(OpaqueDecl {}, "x");
    }
    SECTION("a union without cases")
    {
        expect(UnionDecl {}, "x");
    }
    SECTION("an unnamed field")
    {
        expect(UnionDecl { { { .name = "C", .fields = { { .name = "", .type = t.i64 } } } } }, "");
    }
}

TEST_CASE("Validator.named_types_that_cannot_be_compared")
{
    auto t = TestTree {};
    auto const compare = [&](CompareOp op, TypeId type) {
        t.function("f",
                   { TestTree::param(0, type) },
                   t.add(CompareExpr { op }, t.boolean, { t.local(0, type), t.local(0, type) }));
        return t.messages();
    };
    SECTION("a record has no order")
    {
        t.tree.addTypeDecl(
            { .module = "", .name = "A", .definition = RecordDecl { { { .name = "x", .type = t.i64 } } } });
        CHECK(compare(CompareOp::Lt, t.named("", "A")) == Messages { "A is not ordered" });
    }
    SECTION("only the built-in Size is ordered")
    {
        t.tree.addTypeDecl({
            .module = "",
            .name = "Size",
            .definition = RecordDecl { { { .name = "bytes", .type = t.i64 } } },
        });
        CHECK(compare(CompareOp::Lt, t.named("", "Size")) == Messages { "Size is not ordered" });
    }
    SECTION("the built-in FileMode has no order")
    {
        auto const mode = t.builtinRecord("FileMode", { { .name = "bits", .type = t.i64 } });
        CHECK(compare(CompareOp::Lt, mode) == Messages { "FileMode is not ordered" });
    }
    SECTION("the built-in Markdown has no order")
    {
        auto const markdown = t.builtinRecord("Markdown", { { .name = "content", .type = t.str } });
        CHECK(compare(CompareOp::Lt, markdown) == Messages { "Markdown is not ordered" });
    }
    SECTION("a union with a function in a case")
    {
        t.tree.addTypeDecl({
            .module = "",
            .name = "A",
            .definition =
                UnionDecl {
                    {
                        {
                            .name = "C",
                            .fields = { { .name = "", .type = t.fun({ t.i64 }, t.i64) } },
                        },
                    },
                },
        });
        CHECK(compare(CompareOp::Eq, t.named("", "A")) == Messages { "A is not comparable" });
    }
}

TEST_CASE("Validator.calls")
{
    auto t = TestTree {};
    auto const inc = t.function("inc", { TestTree::param(0, t.i64) }, t.local(0, t.i64));
    auto const generic = t.fun({ t.variable(0), t.list(t.variable(0)) }, t.option(t.variable(0)));
    auto const find = t.builtin("find", generic, 2, { { Constraint::Comparable } });
    auto const shift = t.builtin("shift", t.fun({ t.i64 }, t.i64), 1, {}, { MarkKind::ShiftAmount });
    auto const args = t.builtin("args", t.list(t.str), 0);
    auto const expect = [&](ExprId value, Messages const& messages) {
        t.main({ ignore(t, value) });
        CHECK(t.messages() == messages);
    };
    auto const strings = [&] {
        return t.add(BuiltinExpr { .target = args, .typeArguments = {} }, t.list(t.str));
    };
    auto const callFind = [&](std::vector<TypeId> typeArguments, TypeId type, std::vector<ExprId> arguments) {
        return t.add(CallDirectExpr { .target = find, .typeArguments = std::move(typeArguments) },
                     type,
                     std::move(arguments));
    };

    SECTION("a generic call")
    {
        expect(callFind({ t.str }, t.option(t.str), { t.text(), strings() }), {});
    }
    SECTION("too many arguments")
    {
        expect(t.call(TopLevelRef { inc }, t.i64, { t.integer(), t.integer() }),
               { "'inc' expects 1 argument, got 2" });
    }
    SECTION("too few arguments")
    {
        expect(callFind({ t.str }, t.option(t.str), { t.text() }), { "'find' expects 2 arguments, got 1" });
    }
    SECTION("an argument of another type")
    {
        expect(t.call(TopLevelRef { inc }, t.i64, { t.text() }),
               { "child 1 of callDirect has type str, expected i64" });
    }
    SECTION("an argument that does not follow from the type arguments")
    {
        expect(callFind({ t.i64 }, t.option(t.i64), { t.integer(), strings() }),
               { "child 2 of callDirect has type (list str), expected (list (var 0))" });
    }
    SECTION("another result type")
    {
        expect(callFind({ t.str }, t.option(t.i64), { t.text(), strings() }),
               { "callDirect has type (option i64), expected (option (var 0))" });
    }
    SECTION("missing type arguments")
    {
        expect(callFind({}, t.option(t.str), { t.text(), strings() }),
               { "'find' expects 1 type argument, got 0" });
    }
    SECTION("a type argument that breaks a restriction")
    {
        auto const function = t.fun({ t.i64 }, t.i64);
        expect(callFind({ function },
                        t.option(function),
                        { t.topLevel(inc, function), t.add(ListExpr {}, t.list(function)) }),
               { "(fun i64 i64) is not comparable" });
    }
    SECTION("a call of something that is not listed")
    {
        expect(t.call(BuiltinRef { "nope" }, t.i64, { t.integer() }), { "'nope' is not listed in uses" });
    }
    SECTION("an import that is not listed")
    {
        expect(t.add(ImportExpr { .target = { .module = "geo", .name = "pi" }, .typeArguments = {} }, t.f64),
               { "'geo.pi' is not listed in uses" });
    }
    SECTION("a call of a binding that does not exist")
    {
        expect(t.call(TopLevelRef { BindingId { 9 } }, t.i64, { t.integer() }), { "unknown binding 9" });
    }
    SECTION("a direct call of a value")
    {
        expect(t.call(args, t.str), { "'args' is not a function" });
    }
    SECTION("a partial call")
    {
        auto const partial = PartialExpr { .target = find, .typeArguments = { t.str } };
        expect(t.add(partial, t.fun({ t.list(t.str) }, t.option(t.str)), { t.text() }), {});
    }
    SECTION("a partial call with all arguments")
    {
        expect(
            t.add(PartialExpr { .target = TopLevelRef { inc }, .typeArguments = {} }, t.i64, { t.integer() }),
            { "a partial call of 'inc' takes less than 1 argument, got 1" });
    }
    SECTION("a partial call of a built-in with marks")
    {
        auto const both = t.builtin("both", t.fun({ t.i64, t.i64 }, t.i64), 2, {}, { MarkKind::Overflow });
        expect(t.add(PartialExpr { .target = both, .typeArguments = {} },
                     t.fun({ t.i64 }, t.i64),
                     { t.integer() }),
               { "'both' has marks and can only be called directly" });
    }
    SECTION("a built-in with marks as a value")
    {
        expect(t.add(BuiltinExpr { .target = shift, .typeArguments = {} }, t.fun({ t.i64 }, t.i64)),
               { "'shift' has marks and can only be called directly" });
    }
    SECTION("a call of a built-in with marks")
    {
        auto const call = CallDirectExpr { .target = shift, .typeArguments = {} };
        expect(t.add(call, t.i64, { t.integer() }, { MarkKind::ShiftAmount }), {});
    }
    SECTION("a call of a built-in without its marks")
    {
        expect(t.call(shift, t.i64, { t.integer() }), { "missing mark shiftAmount" });
    }
    SECTION("a value with another type than its binding")
    {
        expect(t.topLevel(inc, t.i64), { "topLevel has type i64, expected (fun i64 i64)" });
    }
    SECTION("an indirect call of a number")
    {
        expect(t.add(CallIndirectExpr {}, t.i64, { t.integer(), t.integer() }),
               { "child 1 of callIndirect has type i64, which does not take 1 argument" });
    }
    SECTION("an indirect call with another argument type")
    {
        expect(t.add(CallIndirectExpr {}, t.i64, { t.topLevel(inc, t.fun({ t.i64 }, t.i64)), t.text() }),
               { "child 2 of callIndirect has type str, expected i64" });
    }
    SECTION("an indirect call with another result type")
    {
        expect(t.add(CallIndirectExpr {}, t.str, { t.topLevel(inc, t.fun({ t.i64 }, t.i64)), t.integer() }),
               { "callIndirect has type str, expected i64" });
    }
}

TEST_CASE("Validator.restrictions")
{
    auto t = TestTree {};
    t.tree.useType({ .module = "builtin", .name = "FileHandle", .definition = OpaqueDecl {} });
    auto const size = t.size();
    auto const handle = t.named("builtin", "FileHandle");
    // A recursive type that has a function two declarations away.
    auto const outer = t.named("", "Outer");
    auto const inner = t.named("", "Inner");
    t.tree.addTypeDecl({
        .module = "",
        .name = "Outer",
        .definition =
            RecordDecl { { { .name = "inner", .type = t.list(inner) }, { .name = "size", .type = size } } },
    });
    t.tree.addTypeDecl({
        .module = "",
        .name = "Inner",
        .definition =
            RecordDecl {
                {
                    { .name = "outer", .type = t.option(outer) },
                    { .name = "f", .type = t.fun({ t.i64 }, t.i64) },
                },
            },
    });
    auto const box = [&](TypeId content) {
        return t.named("", "Box", { content });
    };
    t.tree.addTypeDecl({
        .module = "",
        .name = "Box",
        .parameters = 1,
        .definition = RecordDecl { { { .name = "content", .type = t.variable(0) } } },
    });

    // Asks for one restriction of a type, through a type argument.
    auto const check = [&](TypeId type, Constraint constraint, std::vector<Generic> const& generics = {}) {
        auto tested = t.builtin("test", t.fun({ t.variable(0) }, t.unit), 1, { { constraint } });
        auto const call = CallDirectExpr {
            .target = std::move(tested),
            .typeArguments = { type },
            .position = CallPosition::Tail,
        };
        t.function("f", { TestTree::param(0, type) }, t.add(call, t.unit, { t.local(0, type) }), generics);
        return t.messages();
    };

    SECTION("comparable")
    {
        SECTION("numbers")
        {
            CHECK(check(t.i64, Constraint::Comparable).empty());
        }
        SECTION("Size")
        {
            CHECK(check(size, Constraint::Comparable).empty());
        }
        SECTION("containers")
        {
            CHECK(check(t.tuple({ t.str, box(size) }), Constraint::Comparable).empty());
        }
        SECTION("ref")
        {
            CHECK(check(t.list(t.ref(t.i64)), Constraint::Comparable)
                  == Messages { "(list (ref i64)) is not comparable" });
        }
        SECTION("lazy")
        {
            CHECK(check(t.lazy(t.i64), Constraint::Comparable)
                  == Messages { "(lazy i64) is not comparable" });
        }
        SECTION("seq")
        {
            CHECK(check(t.seq(t.i64), Constraint::Comparable) == Messages { "(seq i64) is not comparable" });
        }
        SECTION("opaque")
        {
            CHECK(check(handle, Constraint::Comparable) == Messages { "FileHandle is not comparable" });
        }
        SECTION("in the arguments of a named type")
        {
            CHECK(check(box(handle), Constraint::Comparable)
                  == Messages { "(Box FileHandle) is not comparable" });
        }
        SECTION("in the fields of a named type")
        {
            CHECK(check(outer, Constraint::Comparable) == Messages { "Outer is not comparable" });
        }
    }
    SECTION("functionFree")
    {
        SECTION("ref of a number")
        {
            CHECK(check(t.ref(handle), Constraint::FunctionFree).empty());
        }
        SECTION("in the fields of a named type")
        {
            CHECK(check(t.ref(outer), Constraint::FunctionFree)
                  == Messages { "(ref Outer) contains a function" });
        }
    }
    SECTION("ordered")
    {
        SECTION("Size")
        {
            CHECK(check(size, Constraint::Ordered).empty());
        }
        SECTION("str")
        {
            CHECK(check(t.str, Constraint::Ordered).empty());
        }
        SECTION("option")
        {
            CHECK(check(t.option(t.i64), Constraint::Ordered) == Messages { "(option i64) is not ordered" });
        }
    }
    SECTION("type variables")
    {
        auto const variable = t.variable(0);
        SECTION("the same restriction")
        {
            CHECK(check(t.list(variable), Constraint::Comparable, { { Constraint::Comparable } }).empty());
        }
        SECTION("ordered implies comparable")
        {
            CHECK(check(variable, Constraint::Comparable, { { Constraint::Ordered } }).empty());
        }
        SECTION("ordered implies functionFree")
        {
            CHECK(check(variable, Constraint::FunctionFree, { { Constraint::Ordered } }).empty());
        }
        SECTION("comparable implies functionFree")
        {
            CHECK(check(variable, Constraint::FunctionFree, { { Constraint::Comparable } }).empty());
        }
        SECTION("functionFree does not imply comparable")
        {
            CHECK(check(variable, Constraint::Comparable, { { Constraint::FunctionFree } })
                  == Messages { "(var 0) is not comparable" });
        }
        SECTION("comparable does not imply ordered")
        {
            CHECK(check(variable, Constraint::Ordered, { { Constraint::Comparable } })
                  == Messages { "(var 0) is not ordered" });
        }
        SECTION("no restriction, inside another type")
        {
            CHECK(check(t.list(variable), Constraint::Comparable, { {} })
                  == Messages { "(list (var 0)) is not comparable" });
        }
    }
}

// }}}
// {{{ marks

TEST_CASE("Validator.requiredMarks")
{
    auto t = TestTree {};
    auto const i8 = t.primitive(Primitive::I8);
    auto const u64 = t.primitive(Primitive::U64);
    auto const marksOf = [&](ExprKind kind, TypeId type, std::vector<ExprId> children = {}) {
        return requiredMarks(t.tree, t.tree.expr(t.add(std::move(kind), type, std::move(children))));
    };
    auto const converted = [&](TypeId from, TypeId to) {
        return marksOf(ConvertExpr {}, to, { t.local(0, from) });
    };
    using enum MarkKind;
    using Kinds = std::vector<MarkKind>;

    CHECK(marksOf(ArithExpr { ArithOp::Add }, t.i64) == Kinds { Overflow });
    CHECK(marksOf(ArithExpr { ArithOp::Sub }, t.u8) == Kinds { Overflow });
    CHECK(marksOf(ArithExpr { ArithOp::Mul }, i8) == Kinds { Overflow });
    CHECK_THAT(marksOf(ArithExpr { ArithOp::Mul }, t.bigint), Catch::Matchers::IsEmpty());
    CHECK(marksOf(ArithExpr { ArithOp::Pow }, t.i64) == Kinds { Overflow, NegativeExponent });
    CHECK(marksOf(ArithExpr { ArithOp::Pow }, t.bigint) == Kinds { NegativeExponent });
    CHECK(marksOf(ArithExpr { ArithOp::Div }, t.i64) == Kinds { Overflow, DivisionByZero });
    CHECK(marksOf(ArithExpr { ArithOp::Div }, t.u8) == Kinds { DivisionByZero });
    CHECK(marksOf(ArithExpr { ArithOp::Div }, t.bigint) == Kinds { DivisionByZero });
    CHECK(marksOf(ArithExpr { ArithOp::Mod }, t.i64) == Kinds { DivisionByZero });

    // A float, unless a literal shows that the result is a number.
    auto const f32 = t.primitive(Primitive::F32);
    auto const isChecked = [&](ArithOp op, std::optional<double> left, std::optional<double> right) {
        auto const operand = [&](std::optional<double> value) {
            return value ? t.add(FloatExpr { *value }, f32) : t.local(0, f32);
        };
        auto const marks = marksOf(ArithExpr { op }, f32, { operand(left), operand(right) });
        CHECK((marks.empty() || marks == Kinds { NotANumber }));
        return !marks.empty();
    };
    auto const x = std::optional<double> {};
    auto const infinite = std::numeric_limits<double>::infinity();
    for (auto const op:
         { ArithOp::Add, ArithOp::Sub, ArithOp::Mul, ArithOp::Div, ArithOp::Mod, ArithOp::Pow })
        CHECK(isChecked(op, x, x));
    for (auto const op: { ArithOp::Add, ArithOp::Sub })
    {
        CHECK_FALSE(isChecked(op, x, 0.0));
        CHECK_FALSE(isChecked(op, 1.5, x));
        CHECK(isChecked(op, x, infinite));
    }
    for (auto const op: { ArithOp::Mul, ArithOp::Div })
    {
        CHECK_FALSE(isChecked(op, x, 2.0));
        CHECK_FALSE(isChecked(op, 2.0, x));
        CHECK(isChecked(op, x, 0.0));
        CHECK(isChecked(op, 0.0, x));
        CHECK(isChecked(op, infinite, x));
        CHECK(isChecked(op, 0.0, 0.0));
    }
    CHECK(isChecked(ArithOp::Mod, x, 2.0));
    CHECK_FALSE(isChecked(ArithOp::Pow, x, 2.0));
    CHECK_FALSE(isChecked(ArithOp::Pow, x, -1.0));
    CHECK(isChecked(ArithOp::Pow, x, 0.5));
    CHECK(isChecked(ArithOp::Pow, 2.0, x));
    CHECK_FALSE(isChecked(ArithOp::Add, x, 1.0));
    // A negative literal counts as one.
    auto const minusTwo = t.add(NegateExpr {}, f32, { t.add(FloatExpr { 2.0 }, f32) });
    CHECK(marksOf(ArithExpr { ArithOp::Mul }, f32, { t.local(0, f32), minusTwo }).empty());
    CHECK(marksOf(NegateExpr {}, f32, { t.local(0, f32) }).empty());
    CHECK(marksOf(NegateExpr {}, t.i64) == Kinds { Overflow });
    CHECK_THAT(marksOf(NegateExpr {}, t.bigint), Catch::Matchers::IsEmpty());
    CHECK(marksOf(IndexExpr {}, t.str) == Kinds { Index });
    CHECK(marksOf(UnreachableExpr {}, t.str) == Kinds { Unreachable });
    CHECK_THAT(marksOf(NotExpr {}, t.boolean), Catch::Matchers::IsEmpty());
    for (auto const op:
         { ArithOp::Add, ArithOp::Sub, ArithOp::Mul, ArithOp::Div, ArithOp::Mod, ArithOp::Pow })
        CHECK_THAT(marksOf(ArithExpr { op }, t.f64), Catch::Matchers::IsEmpty());

    CHECK(converted(t.i64, i8) == Kinds { Narrowing });
    CHECK_THAT(converted(i8, t.i64), Catch::Matchers::IsEmpty());
    CHECK_THAT(converted(t.u8, t.i64), Catch::Matchers::IsEmpty());
    CHECK(converted(t.u8, i8) == Kinds { Narrowing });
    CHECK(converted(i8, u64) == Kinds { Narrowing });
    CHECK(converted(u64, t.i64) == Kinds { Narrowing });
    CHECK_THAT(converted(t.u8, u64), Catch::Matchers::IsEmpty());
    CHECK_THAT(converted(t.i64, t.i64), Catch::Matchers::IsEmpty());
    CHECK(converted(t.bigint, t.i64) == Kinds { Narrowing });
    CHECK_THAT(converted(t.i64, t.bigint), Catch::Matchers::IsEmpty());
    CHECK(converted(t.f64, t.i64) == Kinds { Narrowing });
    CHECK(converted(t.f64, t.bigint) == Kinds { Narrowing });
    CHECK(converted(t.f32, t.bigint) == Kinds { Narrowing });
    CHECK_THAT(converted(t.f64, t.f32), Catch::Matchers::IsEmpty());
    CHECK_THAT(converted(t.bigint, t.f32), Catch::Matchers::IsEmpty());

    auto const shift = t.builtin("shift", t.fun({ t.i64 }, t.i64), 1, {}, { Overflow, ShiftAmount });
    CHECK(marksOf(CallDirectExpr { .target = shift, .typeArguments = {} }, t.i64)
          == Kinds { Overflow, ShiftAmount });
    CHECK_THAT(marksOf(BuiltinExpr { .target = shift, .typeArguments = {} }, t.i64),
               Catch::Matchers::IsEmpty());
}

TEST_CASE("Validator.marks")
{
    auto const divide = [](std::vector<MarkKind> marks) {
        return [kinds = std::move(marks)](TestTree& t) {
            return t.add(ArithExpr { ArithOp::Div }, t.i64, { t.integer(), t.integer() }, kinds);
        };
    };
    checkAll({
        {
            .rule = "an addition without its mark",
            .build =
                [](TestTree& t) {
                    return t.add(ArithExpr { ArithOp::Add }, t.i64, { t.integer(), t.integer() });
                },
            .message = "missing mark overflow",
        },
        {
            .rule = "one of two",
            .build = divide({ MarkKind::Overflow }),
            .message = "missing mark divisionByZero",
        },
        {
            .rule = "another order",
            .build = divide({ MarkKind::DivisionByZero, MarkKind::Overflow }),
            .message = "the marks of arith are not in order",
        },
        {
            .rule = "twice the same kind",
            .build = divide({ MarkKind::Overflow, MarkKind::DivisionByZero, MarkKind::DivisionByZero }),
            .message = "unexpected mark divisionByZero",
        },
        {
            .rule = "a mark on a node that has none",
            .build =
                [](TestTree& t) { return t.add(NotExpr {}, t.boolean, { t.flag() }, { MarkKind::Index }); },
            .message = "unexpected mark index",
        },
        {
            .rule = "a float converted to bigint without a mark",
            .build =
                [](TestTree& t) {
                    return t.add(ConvertExpr {}, t.bigint, { t.add(FloatExpr { 1 }, t.f64) });
                },
            .message = "missing mark narrowing",
        },
    });
}

// }}}
// {{{ deep trees

TEST_CASE("Validator.deep_trees_do_not_overflow_the_stack")
{
    constexpr auto Depth = uint32_t { 100'000 };
    auto t = TestTree {};
    SECTION("expressions")
    {
        auto body = t.flag();
        for ([[maybe_unused]] auto const level: std::views::iota(0U, Depth))
            body = t.add(NotExpr {}, t.boolean, { body });
        t.inFunction(body);
        CHECK_THAT(t.messages(), Catch::Matchers::IsEmpty());
    }
    SECTION("patterns")
    {
        auto pattern = t.any(t.i64);
        for (auto const level: std::views::iota(1U, Depth))
            pattern = t.pattern(AsPattern { .local = LocalId { level }, .name = "p" }, t.i64, { pattern });
        t.inFunction(t.matchOf(t.integer(), { { .pattern = pattern, .body = t.integer() } }, t.i64));
        CHECK_THAT(t.messages(), Catch::Matchers::IsEmpty());
    }
    SECTION("types")
    {
        auto type = t.i64;
        for ([[maybe_unused]] auto const level: std::views::iota(0U, Depth))
            type = t.list(type);
        t.inFunction(t.add(CompareExpr { CompareOp::Eq },
                           t.boolean,
                           { t.add(ListExpr {}, type), t.add(ListExpr {}, type) }));
        CHECK_THAT(t.messages(), Catch::Matchers::IsEmpty());
    }
    SECTION("types that share their parts")
    {
        // Written out, this type has 2^64 parts.
        auto type = t.variable(0);
        for ([[maybe_unused]] auto const level: std::views::iota(0U, 64U))
            type = t.tuple({ type, type });
        auto const same = t.builtin("same", t.fun({ type }, t.unit), 1, { {} });
        auto wide = t.i64;
        for ([[maybe_unused]] auto const level: std::views::iota(0U, 64U))
            wide = t.tuple({ wide, wide });
        auto const call =
            CallDirectExpr { .target = same, .typeArguments = { t.i64 }, .position = CallPosition::Tail };
        t.function("f", { TestTree::param(0, wide) }, t.add(call, t.unit, { t.local(0, wide) }));
        CHECK_THAT(t.messages(), Catch::Matchers::IsEmpty());
    }
}

// }}}
