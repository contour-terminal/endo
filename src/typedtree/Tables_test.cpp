// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <future>
#include <memory>
#include <ranges>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <typedtree/TestTree.hpp>

/// @file Tables_test.cpp
/// Compares what the data tables of the validator lead to with tables written out from
/// docs/internals/typed-tree.md.

using namespace endo::typedtree;
using namespace endo::typedtree::test;

namespace
{

using Kinds = std::vector<MarkKind>;

/// The columns of the tables below.
enum class Column : uint8_t
{
    Signed,
    Unsigned,
    Float,
    BigInt,
};

struct NumberType
{
    Primitive primitive {};
    std::string_view name;
    Column column;
};

constexpr auto NumberTypes = std::to_array<NumberType>({
    { .primitive = Primitive::I8, .name = "i8", .column = Column::Signed },
    { .primitive = Primitive::I16, .name = "i16", .column = Column::Signed },
    { .primitive = Primitive::I32, .name = "i32", .column = Column::Signed },
    { .primitive = Primitive::I64, .name = "i64", .column = Column::Signed },
    { .primitive = Primitive::U8, .name = "u8", .column = Column::Unsigned },
    { .primitive = Primitive::U16, .name = "u16", .column = Column::Unsigned },
    { .primitive = Primitive::U32, .name = "u32", .column = Column::Unsigned },
    { .primitive = Primitive::U64, .name = "u64", .column = Column::Unsigned },
    { .primitive = Primitive::F32, .name = "f32", .column = Column::Float },
    { .primitive = Primitive::F64, .name = "f64", .column = Column::Float },
    { .primitive = Primitive::BigInt, .name = "bigint", .column = Column::BigInt },
});

/// The marks of one kind of node, by Column.
struct MarkRow
{
    std::string_view name;
    ExprKind kind;
    std::array<Kinds, 4> marks;
};

} // namespace

TEST_CASE("Tables.marks_by_node_and_number_type")
{
    using enum MarkKind;
    auto const rows = std::to_array<MarkRow>({
        // name, node, { signed, unsigned, float, bigint }
        { .name = "add",
          .kind = ArithExpr { ArithOp::Add },
          .marks = { { { Overflow }, { Overflow }, { NotANumber }, {} } } },
        { .name = "sub",
          .kind = ArithExpr { ArithOp::Sub },
          .marks = { { { Overflow }, { Overflow }, { NotANumber }, {} } } },
        { .name = "mul",
          .kind = ArithExpr { ArithOp::Mul },
          .marks = { { { Overflow }, { Overflow }, { NotANumber }, {} } } },
        { .name = "div",
          .kind = ArithExpr { ArithOp::Div },
          .marks = { { { Overflow, DivisionByZero },
                       { DivisionByZero },
                       { NotANumber },
                       { DivisionByZero } } } },
        { .name = "mod",
          .kind = ArithExpr { ArithOp::Mod },
          .marks = { { { DivisionByZero }, { DivisionByZero }, { NotANumber }, { DivisionByZero } } } },
        { .name = "pow",
          .kind = ArithExpr { ArithOp::Pow },
          .marks = { { { Overflow, NegativeExponent },
                       { Overflow, NegativeExponent },
                       { NotANumber },
                       { NegativeExponent } } } },
        { .name = "negate", .kind = NegateExpr {}, .marks = { { { Overflow }, { Overflow }, {}, {} } } },
        { .name = "index",
          .kind = IndexExpr {},
          .marks = { { { Index }, { Index }, { Index }, { Index } } } },
        { .name = "unreachable",
          .kind = UnreachableExpr {},
          .marks = { { { Unreachable }, { Unreachable }, { Unreachable }, { Unreachable } } } },
    });

    auto t = TestTree {};
    for (auto const& row: rows)
        for (auto const& type: NumberTypes)
        {
            INFO(row.name << " " << type.name);
            auto const expr = t.add(row.kind, t.primitive(type.primitive));
            CHECK(requiredMarks(t.tree, t.tree.expr(expr)) == row.marks[std::to_underlying(type.column)]);
        }
}

TEST_CASE("Tables.a_u8_addition_needs_its_overflow_mark")
{
    auto t = TestTree {};
    auto const sum = t.add(ArithExpr { ArithOp::Add }, t.u8, { t.local(0, t.u8), t.local(0, t.u8) });
    t.function("f", { TestTree::param(0, t.u8) }, sum);
    CHECK(t.messages() == Messages { "missing mark overflow" });
}

TEST_CASE("Tables.conversions_that_narrow")
{
    // One row for each source type, one character for each target type, both in the order of NumberTypes.
    // `N` says that the conversion has the mark `narrowing`.
    constexpr auto Narrows = std::to_array<std::string_view>({
        // i8 i16 i32 i64 u8 u16 u32 u64 f32 f64 bigint
        "....NNNN...", // i8
        "N...NNNN...", // i16
        "NN..NNNN...", // i32
        "NNN.NNNN...", // i64
        "N..........", // u8
        "NN..N......", // u16
        "NNN.NN.....", // u32
        "NNNNNNN....", // u64
        "NNNNNNNN..N", // f32
        "NNNNNNNN..N", // f64
        "NNNNNNNN...", // bigint
    });
    static_assert(Narrows.size() == NumberTypes.size());

    auto t = TestTree {};
    for (auto const source: std::views::iota(std::size_t { 0 }, NumberTypes.size()))
    {
        REQUIRE(Narrows[source].size() == NumberTypes.size());
        for (auto const target: std::views::iota(std::size_t { 0 }, NumberTypes.size()))
        {
            INFO(NumberTypes[source].name << " to " << NumberTypes[target].name);
            auto const operand = t.local(0, t.primitive(NumberTypes[source].primitive));
            auto const expr = t.add(ConvertExpr {}, t.primitive(NumberTypes[target].primitive), { operand });
            auto const expected = Narrows[source][target] == 'N' ? Kinds { MarkKind::Narrowing } : Kinds {};
            CHECK(requiredMarks(t.tree, t.tree.expr(expr)) == expected);
        }
    }
}

TEST_CASE("Tables.ranges_of_integer_literals")
{
    struct Range
    {
        Primitive type {};
        std::string_view name;
        std::string_view below;
        std::string_view lowest;
        std::string_view highest;
        std::string_view above;
    };

    constexpr auto Ranges = std::to_array<Range>({
        { .type = Primitive::I8,
          .name = "i8",
          .below = "-129",
          .lowest = "-128",
          .highest = "127",
          .above = "128" },
        { .type = Primitive::I16,
          .name = "i16",
          .below = "-32769",
          .lowest = "-32768",
          .highest = "32767",
          .above = "32768" },
        { .type = Primitive::I32,
          .name = "i32",
          .below = "-2147483649",
          .lowest = "-2147483648",
          .highest = "2147483647",
          .above = "2147483648" },
        { .type = Primitive::I64,
          .name = "i64",
          .below = "-9223372036854775809",
          .lowest = "-9223372036854775808",
          .highest = "9223372036854775807",
          .above = "9223372036854775808" },
        { .type = Primitive::U8,
          .name = "u8",
          .below = "-1",
          .lowest = "0",
          .highest = "255",
          .above = "256" },
        { .type = Primitive::U16,
          .name = "u16",
          .below = "-1",
          .lowest = "0",
          .highest = "65535",
          .above = "65536" },
        { .type = Primitive::U32,
          .name = "u32",
          .below = "-1",
          .lowest = "0",
          .highest = "4294967295",
          .above = "4294967296" },
        { .type = Primitive::U64,
          .name = "u64",
          .below = "-1",
          .lowest = "0",
          .highest = "18446744073709551615",
          .above = "18446744073709551616" },
    });

    for (auto const& range: Ranges)
    {
        INFO(range.name);
        auto const rejected = [&](std::string_view value) {
            return Messages { std::string { value } + " is not a value of " + std::string { range.name } };
        };
        auto const checkValue = [&](std::string_view value) {
            auto t = TestTree {};
            auto const literal = t.add(IntExpr { std::string { value } }, t.primitive(range.type));
            t.function("f", { TestTree::param(0, t.i64) }, literal);
            return t.messages();
        };
        CHECK(checkValue(range.lowest).empty());
        CHECK(checkValue(range.highest).empty());
        CHECK(checkValue(range.below) == rejected(range.below));
        CHECK(checkValue(range.above) == rejected(range.above));
    }

    for (auto const* const value:
         { "-1000000000000000000000000000000000000000", "1000000000000000000000000000000000000000" })
    {
        INFO(value);
        auto t = TestTree {};
        t.inFunction(t.add(IntExpr { value }, t.bigint));
        CHECK(t.messages().empty());
    }
}

TEST_CASE("Tables.restrictions_that_a_type_variable_meets")
{
    struct Pair
    {
        Constraint listed;
        Constraint needed;
        std::string_view message; ///< Empty if the variable meets the restriction.
    };
    using enum Constraint;
    constexpr auto Pairs = std::to_array<Pair>({
        { .listed = Ordered, .needed = Ordered, .message = "" },
        { .listed = Ordered, .needed = Comparable, .message = "" },
        { .listed = Ordered, .needed = FunctionFree, .message = "" },
        { .listed = Comparable, .needed = Ordered, .message = "(var 0) is not ordered" },
        { .listed = Comparable, .needed = Comparable, .message = "" },
        { .listed = Comparable, .needed = FunctionFree, .message = "" },
        { .listed = FunctionFree, .needed = Ordered, .message = "(var 0) is not ordered" },
        { .listed = FunctionFree, .needed = Comparable, .message = "(var 0) is not comparable" },
        { .listed = FunctionFree, .needed = FunctionFree, .message = "" },
    });

    for (auto const& pair: Pairs)
    {
        INFO("listed " << static_cast<int>(pair.listed) << ", needed " << static_cast<int>(pair.needed));
        auto t = TestTree {};
        auto const variable = t.variable(0);
        auto const need = t.builtin("need", t.fun({ variable }, t.unit), 1, { { pair.needed } });
        auto const call = t.add(
            CallDirectExpr { .target = need, .typeArguments = { variable }, .position = CallPosition::Tail },
            t.unit,
            { t.local(0, variable) });
        t.function("f", { TestTree::param(0, variable) }, call, { { pair.listed } });
        auto const expected = pair.message.empty() ? Messages {} : Messages { std::string { pair.message } };
        CHECK(t.messages() == expected);
    }
}

TEST_CASE("Tables.ordered_types_that_are_not_numbers")
{
    auto const lessThan = [](TestTree& t, TypeId type) {
        auto const compare =
            t.add(CompareExpr { CompareOp::Lt }, t.boolean, { t.local(0, type), t.local(0, type) });
        t.function("f", { TestTree::param(0, type) }, compare);
        return t.messages();
    };
    auto const span = [](TestTree& t) {
        return t.builtinRecord("TimeSpan", { { .name = "milliseconds", .type = t.i64 } });
    };
    for (auto const& listed:
         std::vector<std::function<TypeId(TestTree&)>> { &TestTree::size, span, &TestTree::dateTime })
    {
        auto t = TestTree {};
        auto const type = listed(t);
        CHECK(lessThan(t, type).empty());
    }

    auto t = TestTree {};
    CHECK(lessThan(t, t.tuple({ t.i64, t.i64 })) == Messages { "(tuple i64 i64) is not ordered" });
}

TEST_CASE("Tables.a_match_on_a_float_has_no_mark")
{
    auto t = TestTree {};
    auto const arm = Arm { .pattern = t.any(t.f64), .guard = {}, .body = t.integer() };
    auto const match = t.matchOf(t.add(FloatExpr { 1 }, t.f64), { arm }, t.i64);
    t.inFunction(match);
    CHECK(requiredMarks(t.tree, t.tree.expr(match)).empty());
    CHECK(t.messages().empty());
}

TEST_CASE("Tables.a_type_that_shares_its_parts_is_checked_once")
{
    // Each level holds the one below twice, so walking every occurrence would take 2^64 steps.
    constexpr auto Depth = 64;
    constexpr auto Deadline = std::chrono::seconds { 60 };

    auto const t = std::make_shared<TestTree>();
    auto type = t->variable(0);
    for ([[maybe_unused]] auto const level: std::views::iota(0, Depth))
        type = t->tuple({ type, type });
    auto const compare =
        t->add(CompareExpr { CompareOp::Eq }, t->boolean, { t->local(0, type), t->local(0, type) });
    t->function("f", { TestTree::param(0, type) }, compare, { { Constraint::Comparable } });

    // A walk that does not end cannot be stopped, so it runs on a thread that is left behind on failure
    // and ends with the process. The thread shares ownership of the tree for that case.
    auto promise = std::promise<Messages> {};
    auto messages = promise.get_future();
    std::thread([t, done = std::move(promise)]() mutable { done.set_value(t->messages()); }).detach();

    REQUIRE(messages.wait_for(Deadline) == std::future_status::ready);
    CHECK(messages.get().empty());
}
