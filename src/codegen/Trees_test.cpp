// SPDX-License-Identifier: Apache-2.0
#include <core/Overloaded.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <expected>
#include <format>
#include <functional>
#include <limits>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <codegen/Builtins.hpp>
#include <codegen/Compiler.hpp>
#include <codegen/Lowering.hpp>
#include <codegen/ModuleBuilder.hpp>
#include <codegen/RuntimeTypes.hpp>
#include <isoline/Features.hpp>
#include <isoline/binary/Decoder.hpp>
#include <isoline/binary/Encoder.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/binary/NameSection.hpp>
#include <isoline/binary/Opcode.hpp>
#include <runtime/Host.hpp>
#include <runtime/RuntimeModule.hpp>
#include <runtime/Session.hpp>
#include <typedtree/TestTree.hpp>
#include <typedtree/Tree.hpp>
#include <typedtree/Validator.hpp>

/// Compiles trees and runs them. The trees are built in C++ until their text form can be read; each stands
/// next to what is expected of it, so that both can move to a file in tests-trees/ then.

using namespace endo::codegen;
using namespace endo::typedtree;

namespace runtime = endo::runtime;

using Catch::Matchers::ContainsSubstring;
using runtime::Completed;
using runtime::Failure;

namespace
{

using enum Primitive;
using enum ArithOp;
using enum CompareOp;
using enum MarkKind;

/// Collects what programs print.
class TestHost final: public runtime::Host
{
  public:
    void write(runtime::Stream stream, std::string_view text) noexcept override
    {
        (stream == runtime::Stream::Output ? output : errors) += text;
    }

    [[nodiscard]] runtime::CtrlC takeInterrupt() noexcept override { return runtime::CtrlC::NotPressed; }

    std::string output;
    std::string errors;
};

/// A program under construction. Every expression added with node() has a range of its own and the marks it
/// needs.
struct Program: test::TestTree
{
    using TestTree::TestTree;

    uint32_t lastLine = 0;
    std::vector<ExprId> statements;
    std::vector<uint32_t> proven; ///< The numbers of the marks that are proven.

    ExprId node(ExprKind kind, TypeId type, std::vector<ExprId> children = {})
    {
        ++lastLine;
        auto expr = Expr {
            .kind = std::move(kind),
            .type = type,
            .range = { .line = lastLine, .column = 1, .endLine = lastLine, .endColumn = 9 },
            .children = std::move(children),
            .marks = {},
        };
        for (auto const mark: requiredMarks(tree, expr))
            expr.marks.push_back(tree.addMark({ .kind = mark, .range = expr.range }));
        return tree.addExpr(std::move(expr));
    }

    /// A literal, written as it is printed.
    ExprId literal(Primitive type, std::string const& text)
    {
        auto const id = primitive(type);
        switch (type)
        {
            case Unit: return node(UnitExpr {}, id);
            case Bool: return node(BoolExpr { text == "true" }, id);
            case F32: return node(FloatExpr { double { std::strtof(text.c_str(), nullptr) } }, id);
            case F64: return node(FloatExpr { std::strtod(text.c_str(), nullptr) }, id);
            default: return node(IntExpr { text }, id);
        }
    }

    ExprId arith(ArithOp op, ExprId left, ExprId right)
    {
        return node(ArithExpr { op }, tree.expr(left).type, { left, right });
    }

    ExprId negate(ExprId operand) { return node(NegateExpr {}, tree.expr(operand).type, { operand }); }

    ExprId compare(CompareOp op, ExprId left, ExprId right)
    {
        return node(CompareExpr { op }, boolean, { left, right });
    }

    ExprId convert(Primitive to, ExprId operand) { return node(ConvertExpr {}, primitive(to), { operand }); }

    ExprId unreachable(TypeId type) { return node(UnreachableExpr {}, type); }

    ExprId callOf(Target target, TypeId type, std::vector<ExprId> arguments, std::vector<TypeId> types = {})
    {
        return node(CallDirectExpr { .target = std::move(target), .typeArguments = std::move(types) },
                    type,
                    std::move(arguments));
    }

    /// Calls a built-in of one generic, the type of the first argument.
    ExprId generic(BuiltinRef target, TypeId type, std::vector<ExprId> arguments)
    {
        auto const argument = tree.expr(arguments.front()).type;
        return callOf(std::move(target), type, std::move(arguments), { argument });
    }

    /// Lists a built-in once.
    BuiltinRef use(std::string const& name,
                   TypeId type,
                   uint32_t arity,
                   std::vector<Generic> generics = { {} },
                   std::vector<MarkKind> marks = {})
    {
        if (tree.findUsedFunction(BuiltinRef { name }) == nullptr)
            return builtin(name, type, arity, std::move(generics), std::move(marks));
        return { name };
    }

    ExprId println(ExprId value)
    {
        return generic(use("println", fun({ variable(0) }, unit), 1), unit, { value });
    }

    ExprId toText(ExprId value)
    {
        return generic(use("toText", fun({ variable(0) }, str), 1), str, { value });
    }

    ExprId shift(std::string const& name, ExprId value, ExprId amount)
    {
        auto const function =
            use(name, fun({ variable(0), i64 }, variable(0)), 2, { {} }, { MarkKind::ShiftAmount });
        return generic(function, tree.expr(value).type, { value, amount });
    }

    /// Adds a statement that prints a value.
    void print(ExprId value) { statements.push_back(println(value)); }

    /// Says that the marks of a node are proven.
    void prove(ExprId id)
    {
        for (auto const mark: tree.expr(id).marks)
            proven.push_back(std::to_underlying(mark));
    }

    [[nodiscard]] ProofTable proofs() const
    {
        auto table = ProofTable {};
        for (auto const mark: proven)
            table.emplace(MarkId { mark }, MarkState::Proven);
        return table;
    }

    /// The failure of the check of @p kind at @p id.
    [[nodiscard]] runtime::Ending failureAt(ExprId id, MarkKind kind) const
    {
        return Failure { .file = tree.fileName(), .kind = kind, .range = tree.expr(id).range };
    }
};

/// What a program does.
struct Expected
{
    std::string output;                    ///< What it prints.
    runtime::Ending ending = Completed {}; ///< How it ends.
};

/// A tree with what is expected of it.
struct TreeCase
{
    std::string name;                        ///< Its name.
    std::function<Expected(Program&)> build; ///< Builds the program and says what it does.
};

std::string describe(runtime::Ending const& ending)
{
    return std::visit(core::Overloaded {
                          [](Completed const&) { return std::string { "completed" }; },
                          [](Failure const& failure) {
                              return std::format("failure of {} in {}, line {}",
                                                 toString(failure.kind),
                                                 failure.file,
                                                 failure.range.line);
                          },
                          [](runtime::Exited const& exited) { return std::format("exit {}", exited.code); },
                          [](runtime::Cancelled const&) { return std::string { "cancelled" }; },
                          [](runtime::Abandoned const& abandoned) { return abandoned.reason; },
                      },
                      ending);
}

/// Compiles a program after checking that its tree is valid.
CompiledModule compiled(Program& program)
{
    program.main(program.statements);
    CHECK(program.messages() == test::Messages {});
    auto module = compile(program.tree, program.proofs());
    INFO((module ? std::string {} : module.error().message));
    REQUIRE(module.has_value());
    return *std::move(module);
}

/// One way to run every tree: on both engines, and once more collecting garbage, where compiled code has to
/// say which of its registers hold references.
struct Setup
{
    std::string_view name;
    runtime::EngineKind engine;
    runtime::GarbageCollection collectGarbage;
};

constexpr auto Setups = std::to_array<Setup>({
    { .name = "compiled",
      .engine = runtime::EngineKind::Compiled,
      .collectGarbage = runtime::GarbageCollection::WhenNeeded },
    { .name = "interpreter",
      .engine = runtime::EngineKind::Interpreter,
      .collectGarbage = runtime::GarbageCollection::WhenNeeded },
    { .name = "compiled, collecting",
      .engine = runtime::EngineKind::Compiled,
      .collectGarbage = runtime::GarbageCollection::AtHostCalls },
});

/// A session with a host of its own.
struct Machine
{
    explicit Machine(Setup const& setup)
    {
        auto created = runtime::Session::create(
            { .engine = setup.engine, .collectGarbage = setup.collectGarbage }, host);
        INFO((created ? std::string {} : created.error()));
        REQUIRE(created.has_value());
        session.emplace(*std::move(created));
    }

    /// Runs a module and compares what it does.
    void run(CompiledModule const& module, Expected const& expected)
    {
        host.output.clear();
        auto const ending = session->run(module);
        INFO((ending ? std::string {} : ending.error()));
        REQUIRE(ending.has_value());
        CHECK(host.output == expected.output);
        CHECK(host.errors.empty());
        CHECK(describe(*ending) == describe(expected.ending));
        CHECK(*ending == expected.ending);
    }

    TestHost host;
    std::optional<runtime::Session> session;
};

/// Compiles and runs trees in every setup, each time all in one session.
void runTrees(std::vector<TreeCase> const& cases)
{
    struct Prepared
    {
        std::string name;
        CompiledModule module;
        Expected expected;
    };

    auto prepared = std::vector<Prepared> {};
    for (auto const& [name, build]: cases)
    {
        INFO(name);
        auto program = Program {};
        auto expected = build(program);
        prepared.push_back({ .name = name, .module = compiled(program), .expected = std::move(expected) });
    }
    for (auto const& setup: Setups)
    {
        auto machine = Machine { setup };
        for (auto const& [name, module, expected]: prepared)
        {
            INFO(setup.name << ": " << name);
            machine.run(module, expected);
        }
    }
}

/// An expression and what it prints.
struct Printed
{
    std::string name;                      ///< What it is, for messages.
    std::function<ExprId(Program&)> build; ///< Builds it.
    std::string text;                      ///< What it prints.
};

/// Prints the values of many expressions in one program.
void runPrinted(std::vector<Printed> const& rows)
{
    auto program = Program {};
    auto expected = Expected {};
    for (auto const& [name, build, text]: rows)
    {
        program.print(build(program));
        expected.output += text + "\n";
    }
    auto const module = compiled(program);
    for (auto const& setup: Setups)
    {
        INFO(setup.name);
        auto machine = Machine { setup };
        auto const ending = machine.session->run(module);
        INFO((ending ? describe(*ending) : ending.error()));
        CHECK((ending && std::holds_alternative<Completed>(*ending)));
        auto lines = std::vector<std::string> {};
        for (auto const line: std::views::split(machine.host.output, '\n'))
            lines.emplace_back(std::string_view { line });
        REQUIRE(lines.size() == rows.size() + 1);
        for (auto const& [row, line]: std::views::zip(rows, lines))
        {
            INFO(row.name);
            CHECK(line == row.text);
        }
    }
}

/// A row of an arithmetic table. Where the result is a mark, the check fails.
struct ArithRow
{
    Primitive type;
    ArithOp op;
    std::string left;
    std::string right;
    std::variant<std::string, MarkKind> result;

    ArithRow(Primitive itsType,
             ArithOp itsOp,
             std::string itsLeft,
             std::string itsRight,
             std::variant<std::string, MarkKind> itsResult):
        type { itsType },
        op { itsOp },
        left { std::move(itsLeft) },
        right { std::move(itsRight) },
        result { std::move(itsResult) }
    {
    }
};

std::string_view nameOf(ArithOp op)
{
    constexpr auto Names = std::to_array<std::string_view>({ "add", "sub", "mul", "div", "mod", "pow" });
    return Names.at(std::to_underlying(op));
}

/// The largest and smallest values of a whole number type.
struct Limits
{
    Primitive type;
    std::string least;
    std::string most;
};

std::vector<Limits> const& wholeTypes()
{
    static auto const rows = std::vector<Limits> {
        { .type = I8, .least = "-128", .most = "127" },
        { .type = I16, .least = "-32768", .most = "32767" },
        { .type = I32, .least = "-2147483648", .most = "2147483647" },
        { .type = I64, .least = "-9223372036854775808", .most = "9223372036854775807" },
        { .type = U8, .least = "0", .most = "255" },
        { .type = U16, .least = "0", .most = "65535" },
        { .type = U32, .least = "0", .most = "4294967295" },
        { .type = U64, .least = "0", .most = "18446744073709551615" },
    };
    return rows;
}

/// Runs a table of arithmetic: the rows with a value in one program, every other in one of its own.
void runArithmetic(std::vector<ArithRow> const& rows)
{
    auto values = std::vector<Printed> {};
    auto failures = std::vector<TreeCase> {};
    for (auto const& row: rows)
    {
        auto const build = [row](Program& program) {
            return program.arith(
                row.op, program.literal(row.type, row.left), program.literal(row.type, row.right));
        };
        auto const name =
            std::format("{} {} {} {}", primitiveInfo(row.type).name, row.left, nameOf(row.op), row.right);
        if (auto const* const text = std::get_if<std::string>(&row.result))
            values.push_back({ .name = name, .build = build, .text = *text });
        else
            failures.push_back(
                { .name = name, .build = [build, kind = std::get<MarkKind>(row.result)](Program& program) {
                     auto const value = build(program);
                     program.print(value);
                     return Expected { .output = "", .ending = program.failureAt(value, kind) };
                 } });
    }
    if (!values.empty())
        runPrinted(values);
    runTrees(failures);
}

} // namespace

// ---- The first program

TEST_CASE("Trees.inc")
{
    // The tree of src/typedtree/testdata/inc.tree.
    auto program = Program { FileKind::Script, "inc.endo" };
    auto const at = [](uint32_t line, uint32_t column, uint32_t endColumn) {
        return SourceRange { .line = line, .column = column, .endLine = line, .endColumn = endColumn };
    };
    auto const add = [&](ExprKind kind,
                         TypeId type,
                         SourceRange range,
                         std::vector<ExprId> children = {},
                         std::vector<MarkId> marks = {}) {
        return program.tree.addExpr({ .kind = std::move(kind),
                                      .type = type,
                                      .range = range,
                                      .children = std::move(children),
                                      .marks = std::move(marks) });
    };
    auto const println = program.use("println", program.fun({ program.variable(0) }, program.unit), 1);
    auto const mark = program.tree.addMark({ .kind = Overflow, .range = at(1, 13, 18) });
    auto const sum = add(ArithExpr { Add },
                         program.i64,
                         at(1, 13, 18),
                         { add(LocalExpr { LocalId { 0 } }, program.i64, at(1, 13, 14)),
                           add(IntExpr { "1" }, program.i64, at(1, 17, 18)) },
                         { mark });
    auto const inc = program.function("inc", { Program::param(0, program.i64) }, sum);
    auto const call = add(CallDirectExpr { .target = TopLevelRef { inc }, .typeArguments = {} },
                          program.i64,
                          at(2, 10, 16),
                          { add(IntExpr { "41" }, program.i64, at(2, 14, 16)) });
    program.statements = { add(CallDirectExpr { .target = println, .typeArguments = { program.i64 } },
                               program.unit,
                               at(2, 1, 17),
                               { call }) };
    auto const module = compiled(program);

    SECTION("prints 42")
    {
        for (auto const& setup: Setups)
        {
            INFO(setup.name);
            Machine { setup }.run(module, { .output = "42\n" });
        }
    }
    SECTION("says what the session needs to know")
    {
        CHECK(module.name.empty());
        CHECK(module.file == "inc.endo");
        REQUIRE(module.marks.size() == 1);
        CHECK(module.marks[0].range == at(1, 13, 18));

        auto const decoded = wasm::decodeModule(module.bytes, isoline::FeatureSet::wasm3());
        REQUIRE(decoded.has_value());
        auto const imported = static_cast<uint32_t>(decoded->importedCount(wasm::ExternKind::Func));
        REQUIRE(module.localNames.size() == 1);
        CHECK(module.localNames[0].function == imported);
        CHECK(module.localNames[0].local == 0);
        CHECK(module.localNames[0].name == "x");

        // Every instruction has the range of the node it comes from.
        auto const instructions = decoded->code.at(0).body.size() + decoded->code.at(1).body.size();
        CHECK(module.positions.size() == instructions);
        CHECK(std::ranges::is_sorted(module.positions, {}, [](SourcePosition const& position) {
            return std::pair { position.function, position.instruction };
        }));
        for (auto const& [function, instruction, range]: module.positions)
        {
            auto const& code = decoded->code.at(function - imported).body.at(instruction);
            INFO(function << ":" << instruction << " " << wasm::opcodeInfo(code.opcode).text);
            CHECK(range.line == function - imported + 1);
            if (code.opcode == wasm::Opcode::I64Add || code.opcode == wasm::Opcode::Throw)
                CHECK(range == at(1, 13, 18));
            if (code.opcode == wasm::Opcode::LocalGet && instruction == 0)
                CHECK(range == at(1, 13, 14));
            if (code.opcode == wasm::Opcode::I64Const && function == imported + 1)
                CHECK(range == at(2, 14, 16));
        }

        auto const section =
            std::ranges::find(decoded->customs, wasm::NameSectionName, &wasm::CustomSection::name);
        REQUIRE(section != decoded->customs.end());
        auto const names = wasm::decodeNameSection(section->bytes);
        REQUIRE(names.has_value());
        CHECK(names->module == "inc.endo");
        CHECK(names->direct.at(std::to_underlying(wasm::NameKind::Function))
              == std::vector { wasm::NameAssoc { .index = imported, .name = "inc" },
                               wasm::NameAssoc { .index = imported + 1, .name = "main" } });
    }
}

// ---- Literals and printing

TEST_CASE("Trees.println_of_every_simple_type")
{
    auto const itself = [](Primitive type, std::string const& text) {
        return Printed {
            .name = std::format("{} {}", primitiveInfo(type).name, text),
            .build = [=](Program& program) { return program.literal(type, text); },
            .text = text,
        };
    };
    auto rows = std::vector<Printed> { itself(Bool, "true"), itself(Bool, "false"), itself(Unit, "()") };
    for (auto const& [type, least, most]: wholeTypes())
        for (auto const& text:
             { std::string { "0" }, std::string { "1" }, std::string { "10" }, least, most })
            rows.push_back(itself(type, text));
    for (auto const type: { I8, I16, I32, I64 })
        rows.push_back(itself(type, "-1"));

    // As they are written, floats are printed.
    for (auto const type: { F32, F64 })
        for (auto const* const text: { "0.0",
                                       "-0.0",
                                       "1.0",
                                       "-1.0",
                                       "100.0",
                                       "0.1",
                                       "1.5",
                                       "0.0001",
                                       "0.00012",
                                       "1e-5",
                                       "1.5e-7",
                                       "-1.5e-7",
                                       "1e16",
                                       "1.5e16",
                                       "-1e16",
                                       "1000000000000000.0",
                                       "nan",
                                       "inf",
                                       "-inf" })
            rows.push_back(itself(type, text));
    for (auto const* const text: { "9007199254740992.0",
                                   "9999999999999998.0",
                                   "1.7976931348623157e308",
                                   "-1.7976931348623157e308",
                                   "2.2250738585072014e-308",
                                   "5e-324",
                                   "0.30000000000000004",
                                   "-0.00012345678901234567",
                                   "1234567890.123456" })
        rows.push_back(itself(F64, text));
    for (auto const* const text:
         { "3.4028235e38", "-3.4028235e38", "1.1754944e-38", "1e-45", "16777216.0", "0.33333334" })
        rows.push_back(itself(F32, text));

    // Not as they are written.
    auto const written = [](Primitive type, std::string const& source, std::string const& text) {
        return Printed {
            .name = source,
            .build = [=](Program& program) { return program.literal(type, source); },
            .text = text,
        };
    };
    rows.push_back(written(F64, "9007199254740993", "9007199254740992.0"));
    rows.push_back(written(F64, "1e15", "1000000000000000.0"));
    rows.push_back(written(F64, "9999999999999999", "1e16"));
    rows.push_back(written(F64, "0.00009999", "9.999e-5"));
    rows.push_back(written(F32, "16777217", "16777216.0"));
    runPrinted(rows);
}

TEST_CASE("Trees.toText_of_every_simple_type")
{
    auto rows = std::vector<Printed> {};
    for (auto const& [type, text]:
         std::vector<std::pair<Primitive, std::string>> { { Bool, "true" },
                                                          { Unit, "()" },
                                                          { I8, "-128" },
                                                          { I64, "-9223372036854775808" },
                                                          { U64, "18446744073709551615" },
                                                          { F32, "0.1" },
                                                          { F64, "-0.0" } })
        rows.push_back({ .name = text,
                         .build = [=](Program& p) { return p.toText(p.literal(type, text)); },
                         .text = text });
    runPrinted(rows);
}

// ---- Arithmetic

TEST_CASE("Trees.arithmetic_of_small_types")
{
    auto rows = std::vector<ArithRow> {
        { I8, Add, "100", "27", "127" },
        { I8, Add, "100", "28", Overflow },
        { I8, Add, "-100", "-28", "-128" },
        { I8, Add, "-100", "-29", Overflow },
        { I8, Add, "-1", "1", "0" },
        { I8, Sub, "-128", "0", "-128" },
        { I8, Sub, "-128", "1", Overflow },
        { I8, Sub, "127", "-1", Overflow },
        { I8, Sub, "0", "-128", Overflow },
        { I8, Mul, "-128", "-1", Overflow },
        { I8, Mul, "-128", "-128", Overflow },
        { I8, Mul, "-64", "2", "-128" },
        { I8, Mul, "64", "2", Overflow },
        { I8, Div, "-128", "-1", Overflow },
        { I8, Div, "-128", "1", "-128" },
        { I8, Div, "-7", "2", "-3" },
        { I8, Div, "7", "-2", "-3" },
        { I8, Div, "1", "0", DivisionByZero },
        { I8, Mod, "-7", "2", "-1" },
        { I8, Mod, "7", "-2", "1" },
        { I8, Mod, "-128", "-1", "0" },
        { I8, Mod, "1", "0", DivisionByZero },
        { I8, Pow, "-2", "7", "-128" },
        { I8, Pow, "2", "7", Overflow },
        { I8, Pow, "0", "0", "1" },
        { I8, Pow, "2", "-1", NegativeExponent },
        { I8, Pow, "-1", "127", "-1" },
        { I8, Pow, "127", "127", Overflow },
        { U8, Add, "200", "55", "255" },
        { U8, Add, "200", "56", Overflow },
        { U8, Sub, "0", "1", Overflow },
        { U8, Sub, "255", "255", "0" },
        { U8, Mul, "15", "17", "255" },
        { U8, Mul, "16", "16", Overflow },
        { U8, Div, "255", "2", "127" },
        { U8, Div, "255", "255", "1" },
        { U8, Div, "0", "0", DivisionByZero },
        { U8, Mod, "255", "16", "15" },
        { U8, Mod, "255", "0", DivisionByZero },
        { U8, Pow, "2", "7", "128" },
        { U8, Pow, "2", "8", Overflow },
        { U8, Pow, "1", "255", "1" },
        { I32, Div, "-2147483648", "-1", Overflow },
        { I32, Mod, "-2147483648", "-1", "0" },
        { I32, Mul, "-2147483648", "-2147483648", Overflow },
        { I32, Pow, "-2", "31", "-2147483648" },
        { I32, Pow, "2147483647", "2147483647", Overflow },
        { U32, Mul, "4294967295", "4294967295", Overflow },
        { U32, Mul, "65535", "65537", "4294967295" },
        { U32, Div, "4294967295", "2", "2147483647" },
        { U32, Mod, "4294967295", "10", "5" },
        { U32, Pow, "4294967295", "2", Overflow },
    };
    // The largest and smallest value of every type.
    for (auto const& [type, least, most]: wholeTypes())
    {
        rows.emplace_back(type, Add, most, "1", Overflow);
        rows.emplace_back(type, Add, most, "0", most);
        rows.emplace_back(type, Sub, least, "1", Overflow);
        rows.emplace_back(type, Sub, most, most, "0");
        rows.emplace_back(type, Mul, most, "2", Overflow);
        rows.emplace_back(type, Mul, most, "1", most);
        rows.emplace_back(type, Div, most, "1", most);
        rows.emplace_back(type, Pow, most, "1", most);
        rows.emplace_back(type, Pow, most, "2", Overflow);
    }
    runArithmetic(rows);
}

TEST_CASE("Trees.arithmetic_of_large_types")
{
    auto const least = std::string { "-9223372036854775808" };
    auto const most = std::string { "9223372036854775807" };
    auto const unsignedMost = std::string { "18446744073709551615" };
    runArithmetic({
        { I64, Add, least, "-1", Overflow },
        { I64, Add, least, most, "-1" },
        { I64, Sub, "0", least, Overflow },
        { I64, Sub, "-1", least, most },
        { I64, Sub, most, "-1", Overflow },
        { I64, Mul, least, "-1", Overflow },
        { I64, Mul, "-1", least, Overflow },
        { I64, Mul, least, least, Overflow },
        { I64, Mul, "4611686018427387904", "-2", least },
        { I64, Mul, "4611686018427387904", "2", Overflow },
        { I64, Mul, "3037000499", "3037000499", "9223372030926249001" },
        { I64, Mul, "3037000500", "3037000500", Overflow },
        { I64, Mul, "4294967296", "4294967296", Overflow },
        { I64, Mul, "0", least, "0" },
        { I64, Div, least, "-1", Overflow },
        { I64, Div, least, "2", "-4611686018427387904" },
        { I64, Div, "-7", "2", "-3" },
        { I64, Div, "1", "0", DivisionByZero },
        { I64, Mod, least, "-1", "0" },
        { I64, Mod, "-7", "2", "-1" },
        { I64, Mod, "7", "-2", "1" },
        { I64, Mod, "0", "0", DivisionByZero },
        { I64, Pow, "-2", "63", least },
        { I64, Pow, "2", "62", "4611686018427387904" },
        { I64, Pow, "2", "63", Overflow },
        { I64, Pow, "-2", "64", Overflow },
        { I64, Pow, "3", "39", "4052555153018976267" },
        { I64, Pow, "3", "40", Overflow },
        { I64, Pow, "10", "18", "1000000000000000000" },
        { I64, Pow, "-1", most, "-1" },
        { I64, Pow, "0", most, "0" },
        { I64, Pow, "0", "0", "1" },
        { I64, Pow, least, "1", least },
        { I64, Pow, least, "0", "1" },
        { I64, Pow, "4294967296", "2", Overflow },
        { I64, Pow, "1", "-1", NegativeExponent },
        { I64, Pow, "2", least, NegativeExponent },
        { U64, Add, unsignedMost, unsignedMost, Overflow },
        { U64, Add, most, "9223372036854775808", unsignedMost },
        { U64, Sub, "9223372036854775808", "9223372036854775809", Overflow },
        { U64, Mul, "4294967295", "4294967297", unsignedMost },
        { U64, Mul, "4294967296", "4294967296", Overflow },
        { U64, Mul, unsignedMost, unsignedMost, Overflow },
        { U64, Div, unsignedMost, "2", most },
        { U64, Div, unsignedMost, unsignedMost, "1" },
        { U64, Div, "1", "0", DivisionByZero },
        { U64, Mod, unsignedMost, "10", "5" },
        { U64, Mod, "1", "0", DivisionByZero },
        { U64, Pow, "2", "63", "9223372036854775808" },
        { U64, Pow, "2", "64", Overflow },
        { U64, Pow, "3", "40", "12157665459056928801" },
        { U64, Pow, "1", unsignedMost, "1" },
    });
}

TEST_CASE("Trees.arithmetic_of_floats")
{
    auto rows = std::vector<ArithRow> {
        { F64, Add, "0.1", "0.2", "0.30000000000000004" },
        { F32, Add, "0.1", "0.2", "0.3" },
        { F64, Add, "9007199254740992", "1", "9007199254740992.0" },
        { F32, Add, "16777216", "1", "16777216.0" },
        { F64, Mul, "1e308", "10", "inf" },
        { F32, Mul, "3e38", "10", "inf" },
        { F64, Pow, "2", "0.5", "1.4142135623730951" },
        { F32, Pow, "2", "0.5", "1.4142135" },
        { F64, Pow, "2", "1023", "8.98846567431158e307" },
    };
    for (auto const type: { F32, F64 })
    {
        rows.append_range(std::vector<ArithRow> {
            { type, Sub, "0.0", "0.0", "0.0" },
            { type, Sub, "inf", "inf", "nan" },
            { type, Mul, "-1.0", "0.0", "-0.0" },
            { type, Div, "1.0", "0.0", "inf" },
            { type, Div, "-1.0", "0.0", "-inf" },
            { type, Div, "0.0", "0.0", "nan" },
            { type, Div, "1.0", "2.0", "0.5" },
            { type, Mod, "5.5", "2.0", "1.5" },
            { type, Mod, "-5.5", "2.0", "-1.5" },
            { type, Mod, "5.5", "-2.0", "1.5" },
            { type, Mod, "-4.0", "2.0", "-0.0" },
            { type, Mod, "1.0", "0.0", "nan" },
            { type, Mod, "1.0", "inf", "1.0" },
            { type, Mod, "inf", "1.0", "nan" },
            { type, Pow, "2.0", "-1.0", "0.5" },
            { type, Pow, "nan", "0.0", "1.0" },
            { type, Pow, "-1.0", "0.5", "nan" },
            { type, Pow, "0.0", "-1.0", "inf" },
        });
    }
    runArithmetic(rows);
}

TEST_CASE("Trees.negate")
{
    auto values = std::vector<Printed> {};
    auto failures = std::vector<TreeCase> {};
    auto const prints = [&](Primitive type, std::string const& operand, std::string const& text) {
        values.push_back({ .name = operand,
                           .build = [=](Program& p) { return p.negate(p.literal(type, operand)); },
                           .text = text });
    };
    auto const fails = [&](Primitive type, std::string const& operand) {
        failures.push_back({ .name = operand, .build = [=](Program& p) {
                                auto const value = p.negate(p.literal(type, operand));
                                p.print(value);
                                return Expected { .output = "", .ending = p.failureAt(value, Overflow) };
                            } });
    };
    for (auto const& [type, least, most]: wholeTypes())
    {
        prints(type, "0", "0");
        if (primitiveInfo(type).numberClass == NumberClass::Signed)
        {
            prints(type, most, "-" + most);
            prints(type, "-1", "1");
            fails(type, least);
        }
        else
        {
            fails(type, "1");
            fails(type, most);
        }
    }
    for (auto const type: { F32, F64 })
    {
        prints(type, "0.0", "-0.0");
        prints(type, "-0.0", "0.0");
        prints(type, "1.5", "-1.5");
        prints(type, "inf", "-inf");
        prints(type, "nan", "nan");
    }
    runPrinted(values);
    runTrees(failures);
}

// ---- Comparison and logic

TEST_CASE("Trees.compare")
{
    auto rows = std::vector<Printed> {};
    auto const add = [&](Primitive type,
                         CompareOp op,
                         std::string const& left,
                         std::string const& right,
                         bool holds) {
        rows.push_back(
            { .name =
                  std::format("{} {} {} {}", primitiveInfo(type).name, left, std::to_underlying(op), right),
              .build =
                  [=](Program& p) { return p.compare(op, p.literal(type, left), p.literal(type, right)); },
              .text = holds ? "true" : "false" });
    };
    /// All operators on two values of which the first is smaller, and on equal ones.
    auto const addAll = [&](Primitive type, std::string const& less, std::string const& more) {
        for (auto const& value: { less, more })
        {
            add(type, Eq, value, value, true);
            add(type, Ne, value, value, false);
            add(type, Lt, value, value, false);
            add(type, Le, value, value, true);
            add(type, Gt, value, value, false);
            add(type, Ge, value, value, true);
        }
        for (auto const& [op, forwards, backwards]:
             std::vector<std::tuple<CompareOp, bool, bool>> { { Eq, false, false },
                                                              { Ne, true, true },
                                                              { Lt, true, false },
                                                              { Le, true, false },
                                                              { Gt, false, true },
                                                              { Ge, false, true } })
        {
            add(type, op, less, more, forwards);
            add(type, op, more, less, backwards);
        }
    };
    for (auto const& [type, least, most]: wholeTypes())
    {
        addAll(type, least, most);
    }
    for (auto const type: { I8, I16, I32, I64 })
        addAll(type, "-1", "0");
    for (auto const type: { F32, F64 })
    {
        addAll(type, "-inf", "inf");
        addAll(type, "1.0", "1.5");
        add(type, Eq, "0.0", "-0.0", true);
        add(type, Lt, "-0.0", "0.0", false);
        for (auto const op: { Eq, Lt, Le, Gt, Ge })
            add(type, op, "nan", "nan", false);
        add(type, Ne, "nan", "nan", true);
        add(type, Ge, "1.0", "nan", false);
    }
    for (auto const op: { Eq, Ne })
        for (auto const left: { false, true })
            for (auto const right: { false, true })
                add(Bool,
                    op,
                    left ? "true" : "false",
                    right ? "true" : "false",
                    (left == right) == (op == Eq));
    add(Unit, Eq, "()", "()", true);
    add(Unit, Ne, "()", "()", false);
    runPrinted(rows);
}

TEST_CASE("Trees.logic")
{
    auto rows = std::vector<Printed> {};
    auto const text = [](bool value) {
        return std::string { value ? "true" : "false" };
    };
    auto const literal = [=](Program& p, bool value) {
        return p.literal(Bool, text(value));
    };
    for (auto const left: { false, true })
    {
        rows.push_back(
            { .name = "not",
              .build = [=](Program& p) { return p.node(NotExpr {}, p.boolean, { literal(p, left) }); },
              .text = text(!left) });
        for (auto const right: { false, true })
        {
            rows.push_back({ .name = "and",
                             .build =
                                 [=](Program& p) {
                                     return p.node(
                                         AndExpr {}, p.boolean, { literal(p, left), literal(p, right) });
                                 },
                             .text = text(left && right) });
            rows.push_back({ .name = "or",
                             .build =
                                 [=](Program& p) {
                                     return p.node(
                                         OrExpr {}, p.boolean, { literal(p, left), literal(p, right) });
                                 },
                             .text = text(left || right) });
        }
    }
    // The right side is not evaluated if the left one decides.
    rows.push_back({ .name = "and stops early",
                     .build =
                         [=](Program& p) {
                             return p.node(
                                 AndExpr {}, p.boolean, { literal(p, false), p.unreachable(p.boolean) });
                         },
                     .text = "false" });
    rows.push_back({ .name = "or stops early",
                     .build =
                         [=](Program& p) {
                             return p.node(
                                 OrExpr {}, p.boolean, { literal(p, true), p.unreachable(p.boolean) });
                         },
                     .text = "true" });
    runPrinted(rows);
}

// ---- Conversions

TEST_CASE("Trees.convert")
{
    struct Row
    {
        Primitive from;
        std::string value;
        Primitive to;
        std::optional<std::string> text; ///< Nothing if the check fails.

        // A constructor, as the many rows below are easier to read without the names of the members.
        Row(Primitive itsFrom, std::string itsValue, Primitive itsTo, std::optional<std::string> itsText):
            from { itsFrom }, value { std::move(itsValue) }, to { itsTo }, text { std::move(itsText) }
        {
        }
    };

    auto rows = std::vector<Row> {};
    auto const numbers = std::vector { I8, I16, I32, I64, U8, U16, U32, U64, F32, F64 };
    auto const isFloat = [](Primitive type) {
        return type == F32 || type == F64;
    };
    for (auto const from: numbers)
        for (auto const to: numbers)
            rows.emplace_back(from, "1", to, isFloat(to) ? "1.0" : "1");

    // The ends of every type go into and out of larger types, and one more than them does not fit.
    for (auto const& [type, least, most]: wholeTypes())
    {
        rows.emplace_back(type, least, type, least);
        rows.emplace_back(type, most, type, most);
        if (type == I64 || type == U64)
            continue;
        auto const isSigned = primitiveInfo(type).numberClass == NumberClass::Signed;
        auto const above = std::to_string(std::stoll(most) + 1);
        auto const below = std::to_string(std::stoll(least) - 1);
        rows.append_range(std::vector<Row> {
            { type, least, I64, least },
            { type, most, I64, most },
            { type, most, U64, most },
            { type, least, U64, isSigned ? std::nullopt : std::optional { least } },
            { I64, least, type, least },
            { I64, most, type, most },
            { U64, most, type, most },
            { F64, least, type, least },
            { F64, most, type, most },
            { F64, most + ".9", type, most },
            { F64, least + ".0", type, least },
            { I64, above, type, std::nullopt },
            { I64, below, type, std::nullopt },
            { U64, above, type, std::nullopt },
            { F64, above, type, std::nullopt },
            { F64, below, type, std::nullopt },
            { F32, "-0.9", type, "0" },
        });
    }
    for (auto const& [type, least, most]: wholeTypes())
        for (auto const from: { F32, F64 })
            for (auto const* const value: { "nan", "inf", "-inf", "1e30", "-1e30" })
                rows.emplace_back(from, value, type, std::nullopt);

    rows.append_range(std::vector<Row> {
        // One bit pattern, two meanings.
        { I8, "-1", U8, std::nullopt },
        { I8, "-1", U32, std::nullopt },
        { U8, "255", I8, std::nullopt },
        { U32, "4294967295", I32, std::nullopt },
        { U32, "4294967295", I64, "4294967295" },
        { I64, "-1", U64, std::nullopt },
        { I64, "-9223372036854775808", U8, std::nullopt },
        { I64, "9223372036854775807", U64, "9223372036854775807" },
        { U64, "18446744073709551615", I64, std::nullopt },
        { U64, "18446744073709551615", I8, std::nullopt },
        { U64, "9223372036854775807", I64, "9223372036854775807" },
        { U64, "9223372036854775808", I64, std::nullopt },
        // From floats to the largest types.
        { F64, "-9223372036854775808", I64, "-9223372036854775808" },
        { F64, "9223372036854775807", I64, std::nullopt },
        { F64, "9223372036854774784", I64, "9223372036854774784" },
        { F64, "-9223372036854777856", I64, std::nullopt },
        { F64, "18446744073709549568", U64, "18446744073709549568" },
        { F64, "18446744073709551616", U64, std::nullopt },
        { F64, "-0.9", U64, "0" },
        { F64, "-1.0", U64, std::nullopt },
        { F32, "4294967296", U32, std::nullopt },
        { F32, "4294967040", U32, "4294967040" },
        { F64, "-128.9", I8, "-128" },
        { F64, "-1.9", I32, "-1" },
        { F64, "-2147483648.9", I32, "-2147483648" },
        // To floats, which rounds.
        { I64, "9007199254740993", F64, "9007199254740992.0" },
        { I64, "-9007199254740993", F64, "-9007199254740992.0" },
        { I32, "16777217", F32, "16777216.0" },
        { I64, "9223372036854775807", F64, "9.223372036854776e18" },
        { U64, "18446744073709551615", F64, "1.8446744073709552e19" },
        { U64, "18446744073709551615", F32, "1.8446744e19" },
        { U32, "4294967295", F64, "4294967295.0" },
        { I8, "-128", F32, "-128.0" },
        // Rounding once, not first to f64 and then to f32.
        { I64, "9007199791611905", F32, "9007200000000000.0" },
        { F64, "0.1", F32, "0.1" },
        { F32, "0.1", F64, "0.10000000149011612" },
        { F64, "1e300", F32, "inf" },
        { F64, "nan", F32, "nan" },
        { F32, "-0.0", F64, "-0.0" },
    });
    auto values = std::vector<Printed> {};
    auto failures = std::vector<TreeCase> {};
    for (auto const& row: rows)
    {
        auto const name =
            std::format("{} {} to {}", primitiveInfo(row.from).name, row.value, primitiveInfo(row.to).name);
        auto const build = [row](Program& p) {
            return p.convert(row.to, p.literal(row.from, row.value));
        };
        if (row.text)
            values.push_back({ .name = name, .build = build, .text = *row.text });
        else
            failures.push_back({ .name = name, .build = [build](Program& p) {
                                    auto const value = build(p);
                                    p.print(value);
                                    return Expected { .output = "", .ending = p.failureAt(value, Narrowing) };
                                } });
    }
    runPrinted(values);
    runTrees(failures);
}

// ---- Built-ins with marks

TEST_CASE("Trees.shifts")
{
    struct Row
    {
        Primitive type;
        std::string name;
        std::string value;
        std::string amount;
        std::optional<std::string> text; ///< Nothing if the check fails.

        Row(Primitive itsType,
            std::string itsName,
            std::string itsValue,
            std::string itsAmount,
            std::optional<std::string> itsText):
            type { itsType },
            name { std::move(itsName) },
            value { std::move(itsValue) },
            amount { std::move(itsAmount) },
            text { std::move(itsText) }
        {
        }
    };

    auto rows = std::vector<Row> {
        { I8, "shiftLeft", "1", "7", "-128" },
        { I8, "shiftLeft", "127", "1", "-2" },
        { I8, "shiftRight", "-128", "7", "-1" },
        { I8, "shiftRight", "-1", "1", "-1" },
        { U8, "shiftLeft", "255", "4", "240" },
        { U8, "shiftRight", "255", "7", "1" },
        { I16, "shiftLeft", "1", "15", "-32768" },
        { U16, "shiftLeft", "1", "15", "32768" },
        { I32, "shiftLeft", "1", "31", "-2147483648" },
        { I32, "shiftRight", "-2147483648", "31", "-1" },
        { U32, "shiftLeft", "4294967295", "31", "2147483648" },
        { U32, "shiftRight", "4294967295", "31", "1" },
        { I64, "shiftLeft", "1", "63", "-9223372036854775808" },
        { I64, "shiftRight", "-9223372036854775808", "63", "-1" },
        { U64, "shiftLeft", "18446744073709551615", "63", "9223372036854775808" },
        { U64, "shiftRight", "18446744073709551615", "63", "1" },
    };
    for (auto const& [type, least, most]: wholeTypes())
        for (auto const* const name: { "shiftLeft", "shiftRight" })
        {
            auto const width = std::to_string(primitiveInfo(type).bits);
            rows.emplace_back(type, name, most, "0", most);
            rows.emplace_back(type, name, "1", width, std::nullopt);
            rows.emplace_back(type, name, "1", "-1", std::nullopt);
            // Its lowest 32 bits are 0.
            rows.emplace_back(type, name, "1", "4294967296", std::nullopt);
        }

    auto values = std::vector<Printed> {};
    auto failures = std::vector<TreeCase> {};
    for (auto const& row: rows)
    {
        auto const name =
            std::format("{} {} {} by {}", row.name, primitiveInfo(row.type).name, row.value, row.amount);
        auto const build = [row](Program& p) {
            return p.shift(row.name, p.literal(row.type, row.value), p.literal(I64, row.amount));
        };
        if (row.text)
            values.push_back({ .name = name, .build = build, .text = *row.text });
        else
            failures.push_back({ .name = name, .build = [build](Program& p) {
                                    auto const value = build(p);
                                    p.print(value);
                                    return Expected { .output = "",
                                                      .ending = p.failureAt(value, ShiftAmount) };
                                } });
    }
    runPrinted(values);
    runTrees(failures);
}

// ---- Marks

TEST_CASE("Trees.proven_marks_are_not_checked")
{
    // Every proof here is wrong, so what the programs do shows that the check is gone.
    auto const proven = [](std::function<ExprId(Program&)> const& build, Expected const& expected) {
        return [=](Program& p) {
            auto const value = build(p);
            p.prove(value);
            p.print(value);
            return expected;
        };
    };
    auto const arith = [](ArithOp op, Primitive type, std::string const& left, std::string const& right) {
        return [=](Program& p) {
            return p.arith(op, p.literal(type, left), p.literal(type, right));
        };
    };
    auto const trap = [](std::string const& reason) {
        return Expected { .output = "", .ending = runtime::Abandoned { reason } };
    };
    runTrees({
        { .name = "overflow, i64",
          .build =
              proven(arith(Add, I64, "9223372036854775807", "1"), { .output = "-9223372036854775808\n" }) },
        { .name = "overflow, u64",
          .build = proven(arith(Mul, U64, "4294967296", "4294967296"), { .output = "0\n" }) },
        { .name = "overflow, i32",
          .build = proven(arith(Add, I32, "2147483647", "1"), { .output = "-2147483648\n" }) },
        { .name = "overflow and negativeExponent",
          .build = proven(arith(Pow, I64, "2", "64"), { .output = "0\n" }) },
        { .name = "negativeExponent", .build = proven(arith(Pow, I64, "1", "-1"), { .output = "1\n" }) },
        { .name = "divisionByZero",
          .build = proven(arith(Div, I64, "1", "0"), trap("integer divide by zero")) },
        { .name = "divisionByZero of mod",
          .build = proven(arith(Mod, U8, "1", "0"), trap("integer divide by zero")) },
        { .name = "overflow of div",
          .build = proven(arith(Div, I64, "-9223372036854775808", "-1"), trap("integer overflow")) },
        { .name = "narrowing",
          .build = proven([](Program& p) { return p.convert(I32, p.literal(I64, "4294967297")); },
                          { .output = "1\n" }) },
        { .name = "shiftAmount",
          .build = proven(
              [](Program& p) { return p.shift("shiftLeft", p.literal(I64, "1"), p.literal(I64, "65")); },
              { .output = "2\n" }) },
        { .name = "unreachable",
          .build = proven([](Program& p) { return p.unreachable(p.i64); }, trap("unreachable")) },
    });
}

TEST_CASE("Trees.only_proven_marks_lose_their_check")
{
    auto const state = GENERATE(as<std::optional<MarkState>> {},
                                std::nullopt,
                                MarkState::Open,
                                MarkState::KeepCheck,
                                MarkState::Proven);
    auto program = Program {};
    auto const sum = program.arith(Add, program.literal(I64, "1"), program.literal(I64, "2"));
    program.print(sum);
    program.main(program.statements);
    auto proofs = ProofTable {};
    if (state)
        proofs.emplace(program.tree.expr(sum).marks.at(0), *state);
    auto const module = compile(program.tree, proofs);
    REQUIRE(module.has_value());
    auto const decoded = wasm::decodeModule(module->bytes, isoline::FeatureSet::wasm3());
    REQUIRE(decoded.has_value());
    CHECK(std::ranges::count(decoded->code.at(0).body, wasm::Opcode::Throw, &wasm::Instruction::opcode)
          == (state == MarkState::Proven ? 0 : 1));
}

TEST_CASE("Trees.failures")
{
    runTrees({
        { .name = "unreachable",
          .build =
              [](Program& p) {
                  p.print(p.literal(I64, "1"));
                  auto const value = p.unreachable(p.i64);
                  p.print(value);
                  return Expected { .output = "1\n", .ending = p.failureAt(value, Unreachable) };
              } },
        { .name = "unreachable as a statement",
          .build =
              [](Program& p) {
                  auto const value = p.unreachable(p.unit);
                  p.statements.push_back(value);
                  p.print(p.literal(I64, "1"));
                  return Expected { .output = "", .ending = p.failureAt(value, Unreachable) };
              } },
        { .name = "operands are evaluated from left to right",
          .build =
              [](Program& p) {
                  auto const left = p.arith(Div, p.literal(I64, "1"), p.literal(I64, "0"));
                  p.print(p.arith(Add, left, p.unreachable(p.i64)));
                  return Expected { .output = "", .ending = p.failureAt(left, DivisionByZero) };
              } },
        { .name = "arguments are evaluated from left to right",
          .build =
              [](Program& p) {
                  auto const first = p.node(LocalExpr { LocalId { 0 } }, p.i64);
                  auto const f =
                      p.function("f", { Program::param(0, p.i64), Program::param(1, p.f32) }, first);
                  auto const left = p.negate(p.literal(I64, "-9223372036854775808"));
                  p.print(p.callOf(TopLevelRef { f }, p.i64, { left, p.unreachable(p.f32) }));
                  return Expected { .output = "", .ending = p.failureAt(left, Overflow) };
              } },
        { .name = "the mark is told from others of the file",
          .build =
              [](Program& p) {
                  p.print(p.arith(Add, p.literal(I64, "1"), p.literal(I64, "1")));
                  auto const second = p.arith(Pow, p.literal(I64, "2"), p.literal(I64, "64"));
                  p.print(second);
                  return Expected { .output = "2\n", .ending = p.failureAt(second, Overflow) };
              } },
    });
}

TEST_CASE("Trees.failure_names_the_right_file")
{
    auto const failing = [](std::string const& file) {
        auto program = Program { FileKind::Script, file };
        auto const value = program.unreachable(program.i64);
        program.print(value);
        auto const ending = program.failureAt(value, Unreachable);
        return std::pair { compiled(program), Expected { .output = "", .ending = ending } };
    };
    auto const first = failing("first.endo");
    auto const second = failing("second.endo");
    for (auto const& setup: Setups)
    {
        INFO(setup.name);
        auto machine = Machine { setup };
        machine.run(first.first, first.second);
        machine.run(second.first, second.second);
    }
}

// ---- Calls

TEST_CASE("Trees.calls")
{
    runTrees({
        { .name = "parameters and results of every simple type",
          .build =
              [](Program& p) {
                  auto expected = Expected {};
                  auto const show = [&](Primitive type, std::string const& text) {
                      auto const id = p.primitive(type);
                      auto const f = p.function(
                          "same", { Program::param(3, id) }, p.node(LocalExpr { LocalId { 3 } }, id));
                      p.print(p.callOf(TopLevelRef { f }, id, { p.literal(type, text) }));
                      expected.output += text + "\n";
                  };
                  for (auto const& [type, least, most]: wholeTypes())
                      show(type, least);
                  show(F32, "0.1");
                  show(F64, "0.1");
                  show(Bool, "true");
                  show(Unit, "()");
                  return expected;
              } },
        { .name = "str as parameter and result",
          .build =
              [](Program& p) {
                  auto const f = p.function(
                      "same", { Program::param(0, p.str) }, p.node(LocalExpr { LocalId { 0 } }, p.str));
                  p.print(p.callOf(TopLevelRef { f }, p.str, { p.toText(p.literal(I64, "7")) }));
                  return Expected { .output = "7\n" };
              } },
        { .name = "parameters of type unit are not passed",
          .build =
              [](Program& p) {
                  auto const second = p.node(LocalExpr { LocalId { 2 } }, p.f64);
                  auto const f = p.function("f",
                                            { Program::param(0, p.unit),
                                              Program::param(1, p.i64),
                                              Program::param(2, p.f64),
                                              Program::param(3, p.unit) },
                                            second);
                  p.print(p.callOf(TopLevelRef { f },
                                   p.f64,
                                   { p.println(p.literal(I64, "1")),
                                     p.literal(I64, "2"),
                                     p.literal(F64, "2.5"),
                                     p.println(p.literal(I64, "3")) }));
                  return Expected { .output = "1\n3\n2.5\n" };
              } },
        { .name = "a function that does nothing",
          .build =
              [](Program& p) {
                  auto const f = p.function("f", { Program::param(0, p.unit) }, p.literal(Unit, "()"));
                  p.statements.push_back(p.callOf(TopLevelRef { f }, p.unit, { p.literal(Unit, "()") }));
                  return Expected {};
              } },
        { .name = "a generic function",
          .build =
              [](Program& p) {
                  auto expected = Expected {};
                  auto const variable = p.variable(0);
                  auto const f = p.function("identity",
                                            { Program::param(0, variable) },
                                            p.node(LocalExpr { LocalId { 0 } }, variable),
                                            { {} });
                  auto const show = [&](ExprId argument, std::string const& text) {
                      auto const type = p.tree.expr(argument).type;
                      p.print(p.callOf(TopLevelRef { f }, type, { argument }, { type }));
                      expected.output += text + "\n";
                  };
                  for (auto const& [type, least, most]: wholeTypes())
                      show(p.literal(type, most), most);
                  for (auto const& [type, text]: std::vector<std::pair<Primitive, std::string>> {
                           { F32, "-0.0" }, { F64, "nan" }, { Bool, "false" }, { Unit, "()" } })
                      show(p.literal(type, text), text);
                  show(p.toText(p.literal(I64, "7")), "7");
                  return expected;
              } },
        { .name = "calls of later functions of a group",
          .build =
              [](Program& p) {
                  auto const first = p.tree.nextBindingId();
                  auto const second = BindingId { std::to_underlying(first) + 1 };
                  auto const x = p.node(LocalExpr { LocalId { 0 } }, p.i64);
                  auto const f = p.function("first",
                                            { Program::param(0, p.i64) },
                                            p.node(CallDirectExpr { .target = TopLevelRef { second },
                                                                    .typeArguments = {},
                                                                    .position = CallPosition::Tail },
                                                   p.i64,
                                                   { x }),
                                            {},
                                            first);
                  p.function("second",
                             { Program::param(0, p.i64) },
                             p.arith(Mul,
                                     p.node(LocalExpr { LocalId { 0 } }, p.i64),
                                     p.node(LocalExpr { LocalId { 0 } }, p.i64)),
                             {},
                             first);
                  p.print(p.callOf(TopLevelRef { f }, p.i64, { p.literal(I64, "-7") }));
                  return Expected { .output = "49\n" };
              } },
    });
}

TEST_CASE("Trees.tail_calls_need_no_stack")
{
    // countdown n = n = 0 or countdown (n - 1)
    runTrees({ { .name = "countdown", .build = [](Program& p) {
                    auto const self = p.tree.nextBindingId();
                    auto const n = [&] {
                        return p.node(LocalExpr { LocalId { 0 } }, p.i64);
                    };
                    auto const isZero = p.compare(Eq, n(), p.literal(I64, "0"));
                    auto const next = p.node(CallDirectExpr { .target = TopLevelRef { self },
                                                              .typeArguments = {},
                                                              .position = CallPosition::Tail },
                                             p.boolean,
                                             { p.arith(Sub, n(), p.literal(I64, "1")) });
                    p.function("countdown",
                               { Program::param(0, p.i64) },
                               p.node(OrExpr {}, p.boolean, { isZero, next }));
                    p.print(p.callOf(TopLevelRef { self }, p.boolean, { p.literal(I64, "100000") }));
                    return Expected { .output = "true\n" };
                } } });
}

// ---- What is refused

namespace
{

/// Compiles a tree that is refused.
/// @return Why.
CompileError refusal(Program& program)
{
    program.main(program.statements);
    auto const module = compile(program.tree, program.proofs());
    REQUIRE_FALSE(module.has_value());
    return module.error();
}

} // namespace

TEST_CASE("Trees.refuses_unchecked_clauses")
{
    auto program = Program {};
    SECTION("of a function")
    {
        auto const body = program.literal(I64, "1");
        program.tree.addBinding(
            { .name = "half",
              .type = program.fun({ program.i64 }, program.i64),
              .generics = {},
              .definition = Function { .params = { Program::param(0, program.i64) },
                                       .body = body,
                                       .captures = {},
                                       .notChecked = { ClauseKind::Requires, ClauseKind::Assume },
                                       .group = {} } });
        auto const error = refusal(program);
        CHECK(error.message == "the function 'half' has clauses that are not checked yet: requires, assume");
        CHECK(error.range == program.tree.expr(body).range);
    }
    SECTION("of the file")
    {
        program.tree.setMain({ .statements = {}, .notChecked = { ClauseKind::Assert }, .cleanup = {} });
        auto const module = compile(program.tree, {});
        REQUIRE_FALSE(module.has_value());
        CHECK(module.error().message
              == "the top level of the file has clauses that are not checked yet: assert");
    }
}

TEST_CASE("Trees.refuses_what_is_not_supported_yet")
{
    auto program = Program {};
    auto const refusedAt = [&](ExprId id, std::string const& message) {
        program.print(id);
        auto const error = refusal(program);
        CHECK(error.message == message);
        CHECK(error.range == program.tree.expr(id).range);
    };
    SECTION("a kind of node")
    {
        refusedAt(program.node(TupleExpr {},
                               program.tuple({ program.i64, program.i64 }),
                               { program.literal(I64, "1"), program.literal(I64, "2") }),
                  "not supported yet: tuple");
    }
    SECTION("a type")
    {
        refusedAt(program.unreachable(program.list(program.i64)), "not supported yet: values of type list");
    }
    SECTION("a number type")
    {
        refusedAt(program.literal(BigInt, "1"), "not supported yet: values of type bigint");
    }
    SECTION("a built-in")
    {
        auto const unknown = program.use("frobnicate", program.fun({ program.i64 }, program.i64), 1, {});
        refusedAt(program.callOf(unknown, program.i64, { program.literal(I64, "1") }),
                  "not supported yet: the built-in 'frobnicate'");
    }
    SECTION("an imported function")
    {
        auto const target = ImportRef { .module = "lib", .name = "f" };
        program.tree.useModule("lib");
        program.tree.useFunction({ .target = target,
                                   .type = program.fun({ program.i64 }, program.i64),
                                   .arity = 1,
                                   .generics = {},
                                   .marks = {} });
        refusedAt(program.callOf(target, program.i64, { program.literal(I64, "1") }),
                  "not supported yet: calls of imported functions");
    }
    SECTION("comparing strings")
    {
        refusedAt(program.compare(Eq,
                                  program.toText(program.literal(I64, "1")),
                                  program.toText(program.literal(I64, "2"))),
                  "not supported yet: comparing values of type str");
    }
    SECTION("a parameter")
    {
        auto const body = program.literal(I64, "1");
        program.function("f", { Program::param(0, program.option(program.i64)) }, body);
        auto const error = refusal(program);
        CHECK(error.message == "not supported yet: values of type option");
        CHECK(error.range == program.tree.expr(body).range);
    }
}

TEST_CASE("Trees.defects_become_errors")
{
    auto program = Program {};
    SECTION("a node without its mark")
    {
        program.print(program.tree.addExpr({ .kind = ArithExpr { Add },
                                             .type = program.i64,
                                             .range = Program::Range,
                                             .children = { program.integer(), program.integer() },
                                             .marks = {} }));
        CHECK(refusal(program).message == "this is a defect of the compiler: a node lacks its mark overflow");
    }
    SECTION("a built-in with other marks than the compiler knows")
    {
        auto const wrong = program.use(
            "println", program.fun({ program.variable(0) }, program.unit), 1, { {} }, { Overflow });
        program.statements.push_back(program.generic(wrong, program.unit, { program.literal(I64, "1") }));
        CHECK_THAT(refusal(program).message, ContainsSubstring("'println' has other marks"));
    }
    SECTION("a local that nothing binds")
    {
        program.print(program.local(7, program.i64));
        CHECK_THAT(refusal(program).message, ContainsSubstring("this is a defect of the compiler"));
    }
}

TEST_CASE("Trees.module_name")
{
    auto const nameOf = [](FileKind kind, std::string const& file) {
        auto program = Program { kind, file };
        return compiled(program).name;
    };
    CHECK(nameOf(FileKind::Script, "dir/tools.endo").empty());
    CHECK(nameOf(FileKind::Session, "prompt").empty());
    CHECK(nameOf(FileKind::Module, "tools.endo") == "tools");
    CHECK(nameOf(FileKind::Module, "some.dir/my.tools.endo") == "my.tools");
    CHECK(nameOf(FileKind::Module, "tools") == "tools");
}

// ---- Parts that trees cannot reach yet

TEST_CASE("LocalStorage.every_place")
{
    auto const types = RuntimeTypes::read(runtime::runtimeModule());
    REQUIRE(types.has_value());
    auto program = Program {};
    auto const proofs = ProofTable {};
    auto builder = ModuleBuilder {};
    auto module = ModuleContext { program.tree, proofs, *types, builder };
    auto const number = representationOf(module, program.i64).value();
    auto const text = representationOf(module, program.str).value();

    auto const slot = [](Representation const& representation) {
        return wasm::FieldType { .storage = { .value = LocalStorage::slotType(representation) },
                                 .mutability = wasm::Mutability::Var };
    };
    auto const frameType = builder.internType(
        wasm::SubType { .composite = wasm::StructType { .fields = { slot(number), slot(text) } } });
    auto const numberGlobal =
        builder.addGlobal({ .type = LocalStorage::slotType(number), .mutability = wasm::Mutability::Var },
                          [](ExpressionBuilder& value) { value.constI64(0); });
    auto const textGlobal = builder.addGlobal(
        { .type = LocalStorage::slotType(text), .mutability = wasm::Mutability::Var },
        [&](ExpressionBuilder& value) { value.emit(wasm::Opcode::RefNull, LocalStorage::slotType(text)); });

    auto& code = builder.addFunction(module.runtimeType("program"), "main");
    builder.exportAs("main", code.ref());
    auto const frame = code.local(refTo(frameType));
    code.emit(wasm::Opcode::StructNewDefault, frameType);
    code.emit(wasm::Opcode::LocalSet, frame);

    auto const pushText = [&](int64_t value) {
        code.constI64(value);
        changeRepresentation(module, code, number, { .layout = Layout::Generic, .value = GenericValue });
        code.emit(wasm::Opcode::Call, module.runtimeFunction("to_text"));
    };
    auto const print = [&](Representation const& from) {
        changeRepresentation(module, code, from, { .layout = Layout::Generic, .value = GenericValue });
        code.emit(wasm::Opcode::Call, module.runtimeFunction("println"));
    };
    auto next = int64_t { 0 };
    for (auto const& storage: std::vector<LocalStorage> {
             { code.local(number.value), number },
             { LocalStorage::FrameSlot { .frame = frame, .type = frameType, .field = 0 }, number },
             { numberGlobal, number },
         })
    {
        // Twice, as a value has to be replaced too.
        for ([[maybe_unused]] auto const round: std::views::iota(0, 2))
            CHECK(storage
                      .write(code,
                             [&] {
                                 code.constI64(++next);
                                 return Lowered {};
                             })
                      .has_value());
        storage.read(code);
        print(number);
    }
    for (auto const& storage: std::vector<LocalStorage> {
             { code.local(text.value), text },
             { LocalStorage::FrameSlot { .frame = frame, .type = frameType, .field = 1 }, text },
             { textGlobal, text },
         })
    {
        CHECK(storage
                  .write(code,
                         [&] {
                             pushText(++next);
                             return Lowered {};
                         })
                  .has_value());
        // As a string that is never null, or the module would not load.
        storage.read(code);
        code.emit(wasm::Opcode::ArrayLen);
        code.emit(wasm::Opcode::Drop);
        storage.read(code);
        print(text);
    }
    auto const nowhere = LocalStorage { std::monostate {}, Representation {} };
    CHECK(nowhere.write(code, [] { return Lowered {}; }).has_value());
    nowhere.read(code);
    CHECK_THROWS_AS((LocalStorage { std::monostate {}, number }), BuilderMisuse);

    auto const failed = nowhere.write(code, [] { return Lowered { notSupported("this") }; });
    CHECK(failed.error().message == "not supported yet: this");

    auto const compiledModule = CompiledModule {
        .name = {},
        .file = "storage.endo",
        .bytes = wasm::encodeModule(builder.finish()),
        .positions = {},
        .localNames = {},
        .marks = {},
    };
    for (auto const& setup: Setups)
    {
        INFO(setup.name);
        Machine { setup }.run(compiledModule, { .output = "2\n4\n6\n7\n8\n9\n" });
    }
}
