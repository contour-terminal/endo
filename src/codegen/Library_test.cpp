// SPDX-License-Identifier: Apache-2.0
#include <core/Overloaded.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_container_properties.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <expected>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <codegen/Builtins.hpp>
#include <codegen/Compiler.hpp>
#include <codegen/Lowering.hpp>
#include <runtime/Host.hpp>
#include <runtime/NativeFunctions.hpp>
#include <runtime/Session.hpp>
#include <runtime/TestLibrary.hpp>
#include <typedtree/TestTree.hpp>
#include <typedtree/Tree.hpp>
#include <typedtree/Validator.hpp>

/// The built-in functions of the catalogue. Programs here take their types from it, so the types that are
/// called are those of the catalogue, and the validator checks the calls.

using namespace endo::codegen;
using namespace endo::typedtree;

namespace runtime = endo::runtime;
namespace natives = endo::runtime::natives;

namespace
{

/// A `val` line of the catalogue.
struct CatalogueRow
{
    std::string name;
    std::string type;               ///< Without its effects.
    std::vector<std::string> marks; ///< As the catalogue calls them.
};

/// The text of a file.
std::string contentOf(char const* path)
{
    auto file = std::ifstream { path, std::ios::binary };
    REQUIRE(file.is_open());
    return { std::istreambuf_iterator<char> { file }, {} };
}

/// What stands in @p text before @p end; the end is taken away as well.
std::string takeUntil(std::string_view& text, std::string_view end)
{
    auto const position = text.find(end);
    auto taken = std::string { text.substr(0, position) };
    text.remove_prefix(position == std::string_view::npos ? text.size() : position + end.size());
    return taken;
}

/// The catalogue.
struct Catalogue
{
    std::vector<CatalogueRow> functions;
    std::map<std::string, std::string, std::less<>> records; ///< The fields of the types, by name.

    static Catalogue read()
    {
        auto result = Catalogue {};
        auto const content = contentOf(ENDO_NATIVES_FILE);
        for (auto rest = std::string_view { content }; !rest.empty();)
        {
            auto const text = takeUntil(rest, "\n");
            auto line = std::string_view { text };
            if (line.starts_with("val "))
            {
                line.remove_prefix(4);
                // Programs cannot name those, but the code generator knows them like all others.
                if (constexpr auto Private = std::string_view { "private " }; line.starts_with(Private))
                    line.remove_prefix(Private.size());
                auto name = takeUntil(line, " : ");
                auto beforeMarks = takeUntil(line, " marks ");
                auto type = std::string_view { beforeMarks };
                auto row = CatalogueRow { .name = name.substr(0, name.find('<')),
                                          .type = takeUntil(type, " uses "),
                                          .marks = {} };
                while (!line.empty())
                    row.marks.push_back(takeUntil(line, ", "));
                result.functions.push_back(std::move(row));
            }
            else if (line.starts_with("type ") && line.contains('{'))
            {
                line.remove_prefix(5);
                auto name = takeUntil(line, " = {");
                auto fields = std::string { line };
                while (!fields.contains('}'))
                    fields += ";" + takeUntil(rest, "\n");
                result.records.emplace(std::move(name), fields.substr(0, fields.find('}')));
            }
        }
        return result;
    }

    [[nodiscard]] CatalogueRow const& function(std::string_view name) const
    {
        auto const row = std::ranges::find(functions, name, &CatalogueRow::name);
        REQUIRE(row != functions.end());
        return *row;
    }
};

Catalogue const& catalogue()
{
    static auto const read = Catalogue::read();
    return read;
}

/// Collects what programs print, and presses Ctrl-C when a test wants it.
class TestHost final: public runtime::Host
{
  public:
    endo::platform::WriteResult write(runtime::Stream stream, std::string_view text) noexcept override
    {
        (stream == runtime::Stream::Output ? output : errors) += text;
        return endo::platform::WriteResult::Complete;
    }

    endo::platform::WriteResult flush() noexcept override
    {
        flushed = output;
        return endo::platform::WriteResult::Complete;
    }

    [[nodiscard]] runtime::CtrlC takeInterrupt() noexcept override
    {
        return isPressed && isPressed() ? runtime::CtrlC::Pressed : runtime::CtrlC::NotPressed;
    }

    std::string output;
    std::string errors;
    std::string flushed;             ///< The output at the last flush().
    std::function<bool()> isPressed; ///< Whether Ctrl-C is pressed when the program asks.
};

/// A program that calls functions of the catalogue.
struct Program: test::TestTree
{
    explicit Program(FileKind kind = FileKind::Script, std::string fileName = "test.endo"):
        TestTree { kind, std::move(fileName) }
    {
    }

    std::vector<ExprId> statements;

    /// Reads a type as the catalogue writes it, up to a character that does not belong to it.
    TypeId type(std::string_view& text)
    {
        auto parameter = simpleType(text);
        if (!text.starts_with(" -> "))
            return parameter;
        text.remove_prefix(4);
        return fun({ parameter }, type(text));
    }

    TypeId simpleType(std::string_view& text)
    {
        if (text.starts_with('('))
        {
            text.remove_prefix(1);
            auto const inner = type(text);
            text.remove_prefix(1);
            return inner;
        }
        auto const name = std::string { text.substr(0, text.find_first_of("<>, );")) };
        text.remove_prefix(name.size());
        auto arguments = std::vector<TypeId> {};
        if (text.starts_with('<'))
            while (!text.starts_with('>'))
            {
                text.remove_prefix(text.starts_with(", ") ? 2 : 1);
                arguments.push_back(type(text));
            }
        if (!arguments.empty())
            text.remove_prefix(1);

        if (name.starts_with('\''))
            return variable(0);
        if (name == "list")
            return list(arguments.at(0));
        if (name == "option")
            return option(arguments.at(0));
        if (name == "result")
            return result(arguments.at(0), arguments.at(1));
        if (name == "FileHandle")
            return fileHandle();
        if (auto const record = catalogue().records.find(name); record != catalogue().records.end())
            return builtinType(name, record->second);
        for (auto const which: { Primitive::I8,
                                 Primitive::I16,
                                 Primitive::I32,
                                 Primitive::I64,
                                 Primitive::U8,
                                 Primitive::U16,
                                 Primitive::U32,
                                 Primitive::U64,
                                 Primitive::F32,
                                 Primitive::F64,
                                 Primitive::BigInt,
                                 Primitive::Bool,
                                 Primitive::Str,
                                 Primitive::Unit })
            if (primitiveInfo(which).name == name)
                return primitive(which);
        FAIL("unknown type " << name);
        return {};
    }

    TypeId typeOf(std::string_view text) { return type(text); }

    TypeId fileHandle()
    {
        auto const handle = named("builtin", "FileHandle");
        if (tree.findTypeDecl("builtin", "FileHandle") == nullptr)
        {
            tree.useType({ .module = "builtin",
                           .name = "FileHandle",
                           .closedBy = BuiltinRef { "File.close" },
                           .definition = OpaqueDecl {} });
            builtin("File.close", fun({ handle }, unit), 1);
        }
        return handle;
    }

    TypeId builtinType(std::string const& name, std::string_view fields)
    {
        if (tree.findTypeDecl("builtin", name) == nullptr)
        {
            auto read = std::vector<Field> {};
            while (!fields.empty())
            {
                auto const text = takeUntil(fields, ";");
                auto field = std::string_view { text };
                field.remove_prefix(std::min(field.find_first_not_of(' '), field.size()));
                if (field.empty())
                    continue;
                auto fieldName = takeUntil(field, ": ");
                read.push_back({ .name = std::move(fieldName), .type = type(field) });
            }
            builtinRecord(name, std::move(read));
        }
        return named("builtin", name);
    }

    /// Lists a function of the catalogue once.
    BuiltinRef use(std::string const& name)
    {
        auto target = BuiltinRef { name };
        if (tree.findUsedFunction(target) != nullptr)
            return target;
        auto const& row = catalogue().function(name);
        auto const read = typeOf(row.type);
        // Handles are listed together with their closing function.
        if (tree.findUsedFunction(target) != nullptr)
            return target;
        auto marks = std::vector<MarkKind> {};
        for (auto const& mark: row.marks)
            marks.push_back(markCalled(mark));
        auto arity = uint32_t { 0 };
        for (auto rest = read; std::holds_alternative<FunctionType>(tree.types()[rest]); ++arity)
            rest = std::get<FunctionType>(tree.types()[rest]).result;
        auto const isGeneric = row.type.contains('\'');
        return builtin(
            name, read, arity, isGeneric ? std::vector<Generic> { {} } : std::vector<Generic> {}, marks);
    }

    static MarkKind markCalled(std::string_view name)
    {
        for (auto const kind: { MarkKind::Overflow,
                                MarkKind::DivisionByZero,
                                MarkKind::NegativeExponent,
                                MarkKind::NotANumber,
                                MarkKind::ShiftAmount })
            if (toString(kind) == name)
                return kind;
        FAIL("unknown mark " << name);
        return {};
    }

    /// Calls a function of the catalogue.
    /// @param name Its name.
    /// @param arguments Its arguments; none for a function of `()`.
    ExprId of(std::string const& name, std::vector<ExprId> arguments)
    {
        auto const target = use(name);
        auto const& used = *tree.findUsedFunction(target);
        if (arguments.empty())
            arguments.push_back(nothing());
        auto returned = used.type;
        for ([[maybe_unused]] auto const& argument: arguments)
            returned = std::get<FunctionType>(tree.types()[returned]).result;
        auto typeArguments = std::vector<TypeId> {};
        if (!used.generics.empty())
        {
            typeArguments.push_back(variableFor(tree.expr(arguments.front()).type));
            returned = substituted(returned, typeArguments.front());
        }
        return node(CallDirectExpr { .target = target, .typeArguments = typeArguments },
                    returned,
                    std::move(arguments));
    }

    /// Adds an expression with the marks it needs.
    ExprId node(ExprKind kind, TypeId type, std::vector<ExprId> children)
    {
        auto expr = Expr { .kind = std::move(kind),
                           .type = type,
                           .range = Range,
                           .children = std::move(children),
                           .marks = {} };
        for (auto const mark: requiredMarks(tree, expr))
            expr.marks.push_back(tree.addMark({ .kind = mark, .range = Range }));
        return tree.addExpr(std::move(expr));
    }

    /// @p type with @p argument for the type variable.
    TypeId substituted(TypeId type, TypeId argument)
    {
        auto const known = tree.types()[type];
        if (std::holds_alternative<TypeVariable>(known))
            return argument;
        if (auto const* const isOption = std::get_if<OptionType>(&known))
            return option(substituted(isOption->value, argument));
        if (auto const* const isList = std::get_if<ListType>(&known))
            return list(substituted(isList->element, argument));
        return type;
    }

    /// A lambda whose value is that of a call.
    ExprId calling(std::vector<Param> params, ExprId call)
    {
        auto body = tree.expr(call);
        std::get<CallDirectExpr>(body.kind).position = CallPosition::Tail;
        return lambda(std::move(params), tree.addExpr(std::move(body)));
    }

    /// What the type variable of a function stands for if its first argument has the type @p type: the
    /// elements of a list, the result of a function, or the type itself.
    TypeId variableFor(TypeId type)
    {
        auto const& known = tree.types()[type];
        if (auto const* const isList = std::get_if<ListType>(&known))
            return isList->element;
        if (auto const* const isFunction = std::get_if<FunctionType>(&known))
            return isFunction->result;
        return type;
    }

    ExprId valueOf(std::string const& name)
    {
        auto const target = use(name);
        return add(BuiltinExpr { .target = target, .typeArguments = {} },
                   tree.findUsedFunction(target)->type);
    }

    ExprId number(Primitive type, std::string value)
    {
        if (type == Primitive::F32 || type == Primitive::F64)
            return add(FloatExpr { std::stod(value) }, primitive(type));
        return add(IntExpr { std::move(value) }, primitive(type));
    }

    ExprId listOf(TypeId element, std::vector<ExprId> elements)
    {
        return add(ListExpr {}, list(element), std::move(elements));
    }

    void print(ExprId value)
    {
        auto const target = use("println");
        auto const type = tree.expr(value).type;
        statements.push_back(
            add(CallDirectExpr { .target = target, .typeArguments = { type } }, unit, { value }));
    }

    /// Prints what @p used makes of the content of an `Ok`, or the error.
    void printOk(ExprId value, std::function<ExprId(ExprId)> const& used)
    {
        auto const type = tree.expr(value).type;
        auto const types = std::get<ResultType>(tree.types()[type]);
        auto const target = use("println");
        auto const println = [&](ExprId printed) {
            return add(CallDirectExpr { .target = target, .typeArguments = { tree.expr(printed).type } },
                       unit,
                       { printed });
        };
        auto const body = println(used(local(0, types.ok)));
        auto const failed = println(local(1, types.error));
        statements.push_back(
            matchOf(value,
                    { Arm { .pattern = pattern(CasePattern { "Ok" }, type, { bind(0, types.ok) }),
                            .guard = {},
                            .body = body },
                      Arm { .pattern = pattern(CasePattern { "Error" }, type, { bind(1, types.error) }),
                            .guard = {},
                            .body = failed } },
                    unit));
    }
};

/// An ending in words.
std::string text(std::expected<runtime::Ending, std::string> const& ending)
{
    if (!ending)
        return "error: " + ending.error();
    return std::visit(core::Overloaded {
                          [](runtime::Completed const&) { return std::string { "completed" }; },
                          [](runtime::Failure const& it) { return std::string { toString(it.kind) }; },
                          [](runtime::RuntimeFailure const& it) { return it.message; },
                          [](runtime::Failed const& failed) {
                              return std::format("failed {}: {}", failed.code, failed.message);
                          },
                          [](runtime::Exited const& it) { return std::format("exit {}", it.code); },
                          [](runtime::Cancelled const&) { return std::string { "cancelled" }; },
                          [](runtime::NobodyReads const&) { return std::string { "nobody reads" }; },
                          [](runtime::LimitReached const&) { return std::string { "limit reached" }; },
                          [](runtime::Abandoned const& it) { return it.reason; },
                      },
                      *ending);
}

/// A session with a system of its own.
struct Machine
{
    explicit Machine(runtime::EngineKind engine):
        session { runtime::Session::create(
                      { .engine = engine,
                        // It also finds references that the host functions do not keep properly.
                        .collectGarbage = engine == runtime::EngineKind::Compiled
                                              ? runtime::GarbageCollection::AtHostCalls
                                              : runtime::GarbageCollection::WhenNeeded,
                        .library = &system.library },
                      host)
                      .value() }
    {
    }

    /// Runs a program.
    /// @return How it ended.
    std::string run(Program& program)
    {
        program.main(program.statements);
        CHECK_THAT(program.messages(), Catch::Matchers::IsEmpty());
        auto const module = compile(program.tree, {});
        INFO((module ? std::string {} : module.error().message));
        REQUIRE(module.has_value());
        return text(session.run(*module));
    }

    TestHost host;
    runtime::testing::TestLibrary system;
    runtime::Session session;
};

/// The rest of a test runs once with each.
runtime::EngineKind eachEngine()
{
    return GENERATE(runtime::EngineKind::Interpreter, runtime::EngineKind::Compiled);
}

/// What a value prints as.
struct Printed
{
    std::function<ExprId(Program&)> build;
    std::string expected;
};

/// Prints values in one program and compares.
void checkPrinted(Machine& machine, std::vector<Printed> const& rows)
{
    auto program = Program {};
    auto expected = std::string {};
    for (auto const& [build, line]: rows)
    {
        program.print(build(program));
        expected += line + "\n";
    }
    CHECK(machine.run(program) == "completed");
    CHECK(machine.host.output == expected);
}

} // namespace

TEST_CASE("Library.is_the_catalogue")
{
    auto described = std::map<std::string, std::string, std::less<>> {};
    for (auto const& functions:
         { runtime::pureFunctions(), runtime::promptNatives(), runtime::systemFunctions() })
        for (auto const& native: functions)
            CHECK(described.emplace(native.function.name, native.type).second);

    // These belong to the language or to the functions written in Endo.
    auto others = std::set<std::string, std::less<>> { "append", "args", "force" };
    CHECK(described.at("args") == "list<str>");
    described.erase("args");
    for (auto const& row: catalogue().functions)
    {
        INFO(row.name);
        CHECK_FALSE(others.contains(row.name));
        auto const* const builtin = findBuiltin(row.name);
        REQUIRE(builtin != nullptr);
        auto const marks =
            builtin->marks
            | std::views::transform([](MarkKind kind) { return std::string { toString(kind) }; })
            | std::ranges::to<std::vector>();
        CHECK(marks == row.marks);
        if (builtin->home == BuiltinHome::InPlace)
            CHECK_NOTHROW(builtinInPlace(row.name));
        auto const native = described.find(row.name);
        CHECK((native != described.end()) == (builtin->home == BuiltinHome::Host));
        // Who owns an argument is not a part of its type in C++.
        auto type = row.type;
        if (type.starts_with("own "))
            type.erase(0, std::string_view { "own " }.size());
        if (native != described.end())
            CHECK(native->second == type);
        others.insert(row.name);
    }
    // Those written in Endo are compared where their trees are, see src/program.
    for (auto const& builtin: builtins())
        // Those of the prompt are for the checker only.
        CHECK((others.contains(builtin.name) || builtin.home == BuiltinHome::Library
               || isPromptBuiltin(builtin.name)));
    CHECK(described.size() + 1
          == static_cast<std::size_t>(std::ranges::count(builtins(), BuiltinHome::Host, &Builtin::home)));
}

TEST_CASE("Library.values_cross")
{
    auto machine = Machine { eachEngine() };
    machine.system.provider.setProcesses({ endo::platform::ProcessEntry {
        .pid = 7, .ppid = 1, .user = "me", .cpuPercent = 1.5, .memKb = 2, .command = "endo" } });
    machine.system.manager.onWait([](auto, auto) { return endo::platform::WaitResult { .exitCode = 3 }; });
    checkPrinted(
        machine,
        {
            // Numbers, bool and str as they are.
            { .build = [](Program& p) { return p.of("trim", { p.text(" a ") }); }, .expected = "a" },
            { .build = [](Program& p) { return p.of("contains", { p.text("b"), p.text("abc") }); },
              .expected = "true" },
            { .build = [](Program& p) { return p.of("rand", { p.integer("-5"), p.integer("-5") }); },
              .expected = "-5" },
            { .build = [](Program& p) { return p.valueOf("Path.separator"); }, .expected = "/" },
            // Options, results and lists of all that can be in them.
            { .build = [](Program& p) { return p.of("parseF64", { p.text("-1.5") }); },
              .expected = "Ok -1.5" },
            { .build = [](Program& p) { return p.of("parseI64", { p.text("x") }); },
              .expected = "Error \"not a whole number\"" },
            { .build = [](Program& p) { return p.of("env", { p.text("PATH") }); },
              .expected = "Some \"/bin\"" },
            { .build = [](Program& p) { return p.of("env", { p.text("NONE") }); }, .expected = "None" },
            { .build = [](Program& p) { return p.of("File.writeAll", { p.text("new"), p.text("x") }); },
              .expected = "Ok ()" },
            { .build = [](Program& p) { return p.of("bytes", { p.text("aä") }); },
              .expected = "[97; 195; 164]" },
            { .build = [](Program& p) { return p.of("split", { p.text(","), p.text(",") }); },
              .expected = R"([""; ""])" },
            { .build = [](Program& p) { return p.of("lines", { p.text("") }); }, .expected = "[]" },
            { .build = [](Program& p) { return p.valueOf("Path.delimiter"); }, .expected = ":" },
            // Records.
            { .build = [](Program& p) { return p.of("DateTime.fromEpoch", { p.integer("-1") }); },
              .expected = "1969-12-31 23:59:59" },
            { .build = [](Program& p) { return p.of("exec", { p.text("tool"), p.listOf(p.str, {}) }); },
              .expected = R"(Error { code = 3; message = "'tool' ended with 3" })" },
            { .build = [](Program& p) { return p.of("ls", { p.text("file") }); },
              .expected = R"(Ok [{ name = "file"; size = 1.5 KB; mode = rw-r--r--; )"
                          R"(mtime = 2023-11-14 22:13:20; isDir = false; isSymlink = false; target = ""; )"
                          R"(path = "/w/file" }])" },
            { .build = [](Program& p) { return p.of("Shell.bind", { p.text("ctrl+y"), p.text("yank") }); },
              .expected = R"(Error { code = 126; message = "Shell.bind: there is no shell here" })" },
            { .build = [](Program& p) { return p.of("Shell.unbind", { p.text("ctrl+y") }); },
              .expected = R"(Error { code = 126; message = "Shell.unbind: there is no shell here" })" },
            { .build = [](Program& p) { return p.of("Shell.resetBindings", {}); },
              .expected =
                  R"(Error { code = 126; message = "Shell.resetBindings: there is no shell here" })" },
            { .build = [](Program& p) { return p.of("ps", {}); },
              .expected =
                  R"([{ pid = 7; ppid = 1; user = "me"; cpu = 1.5; mem = 2 KB; command = "endo" }])" },
            { .build = [](Program& p) { return p.of("markdown", { p.text("# a") }); }, .expected = "# a" },
            { .build = [](Program& p) { return p.of("Completion.described", { p.text("a"), p.text("b") }); },
              .expected = R"({ text = "a"; description = "b"; detail = "" })" },
            { .build = [](Program& p) { return p.of("File.open", { p.text("file"), p.text("r") }); },
              .expected = "Ok <FileHandle>" },
            // Into a function: a list and records, those made by the program and those made by the host.
            { .build =
                  [](Program& p) {
                      return p.of("join", { p.text("-"), p.listOf(p.str, { p.text("a"), p.text("b") }) });
                  },
              .expected = "a-b" },
            { .build =
                  [](Program& p) {
                      return p.of("formatMode", { p.of("FileMode.fromBits", { p.integer("493") }) });
                  },
              .expected = "rwxr-xr-x" },
            { .build =
                  [](Program& p) { return p.of("Markdown.toText", { p.of("markdown", { p.text("# a") }) }); },
              .expected = "a" },
            { .build =
                  [](Program& p) {
                      return p.of("Completion.text", { p.of("Completion.entry", { p.text("a") }) });
                  },
              .expected = "a" },
            // The marks for the arguments of a command change nothing.
            { .build = [](Program& p) { return p.of("Command.data", { p.text("-rf ä") }); },
              .expected = "-rf ä" },
            { .build =
                  [](Program& p) {
                      return p.of("Command.dataWords",
                                  { p.listOf(p.str, { p.text("-r"), p.text(""), p.text("--") }) });
                  },
              .expected = R"(["-r"; ""; "--"])" },
            { .build = [](Program& p) { return p.of("Command.dataWords", { p.listOf(p.str, {}) }); },
              .expected = "[]" },
        });
}

TEST_CASE("Library.objects_of_the_host_are_those_of_the_program")
{
    auto machine = Machine { eachEngine() };
    // A field is read, so the struct has to be the same type.
    auto program = Program {};
    auto const time = program.of("DateTime.fromEpoch", { program.integer("0") });
    program.print(program.add(FieldExpr { "year" }, program.i64, { time }));
    // A file is read through its handle.
    program.printOk(program.of("File.open", { program.text("file"), program.text("r") }),
                    [&](ExprId file) { return program.of("File.readLine", { file }); });
    CHECK(machine.run(program) == "completed");
    CHECK(machine.host.output == "1970\nOk Some \"one\"\n");
}

TEST_CASE("Library.output_is_written_before_the_program_waits")
{
    auto machine = Machine { eachEngine() };
    auto program = Program {};
    program.print(program.text("a"));
    program.statements.push_back(
        program.of("sleep", { program.of("TimeSpan.fromSeconds", { program.integer("2") }) }));
    machine.host.isPressed = [&] {
        return machine.host.flushed == "a\n";
    };
    CHECK(machine.run(program) == "cancelled");
}

TEST_CASE("Library.functions_are_called_back")
{
    auto machine = Machine { eachEngine() };
    machine.system.server.requests = { "/a", "/b\xFF" };
    auto program = Program {};
    auto const wait = program.of("sleep", { program.of("TimeSpan.fromSeconds", { program.integer("2") }) });
    program.print(program.of("time", { program.calling({ Program::param(0, program.unit) }, wait) }));
    auto lastLocal = uint32_t { 0 };
    auto const echo = [&] {
        ++lastLocal;
        return program.calling({ Program::param(lastLocal, program.str) },
                               program.of("toUpper", { program.local(lastLocal, program.str) }));
    };
    program.print(program.of("httpServe", { program.integer("8080"), echo() }));
    program.print(program.of("httpServe", { program.integer("0"), echo() }));
    program.print(program.of("httpServe", { program.integer("1"), echo() }));
    // Only once both requests were answered.
    machine.host.isPressed = [&] {
        return machine.system.server.answers.size() == 2;
    };
    CHECK(machine.run(program) == "completed");
    CHECK(machine.host.output == "2s\n0\n1\n1\n");
    CHECK(machine.system.server.answers == std::vector<std::string> { "/A", "/B\uFFFD" });
}

TEST_CASE("Library.programs_end_in_native_functions")
{
    struct Row
    {
        std::string name;
        std::function<ExprId(Program&)> build;
        std::string expected;
    };

    auto const engine = eachEngine();
    for (auto const& [name, build, expected]: {
             Row { .name = "a handler fails",
                   .build =
                       [](Program& p) {
                           auto const big = p.integer("9223372036854775807");
                           auto const kilobytes = p.of("Size.fromKB", { big });
                           auto const body = p.of("toText", { kilobytes });
                           return p.of("httpServe",
                                       { p.integer("8080"), p.calling({ Program::param(0, p.str) }, body) });
                       },
                   .expected = "overflow" },
             Row { .name = "sleep",
                   .build =
                       [](Program& p) {
                           return p.of("sleep", { p.of("TimeSpan.fromDays", { p.integer("1") }) });
                       },
                   .expected = "cancelled" },
             Row { .name = "exec",
                   .build = [](Program& p) { return p.of("exec", { p.text("tool"), p.listOf(p.str, {}) }); },
                   .expected = "cancelled" },
             Row { .name = "fetch",
                   .build = [](Program& p) { return p.of("fetch", { p.text("http://host/a") }); },
                   .expected = "cancelled" },
             Row { .name = "repeat",
                   .build =
                       [](Program& p) { return p.of("repeat", { p.integer("1099511627776"), p.text("a") }); },
                   .expected = "out of memory" },
         })
    {
        INFO(name);
        auto machine = Machine { engine };
        machine.system.server.requests = { "/" };
        machine.host.isPressed = [] {
            return true;
        };
        auto program = Program {};
        program.print(build(program));
        CHECK(machine.run(program) == expected);
        CHECK(machine.host.output.empty());
    }
}

TEST_CASE("Library.output")
{
    auto machine = Machine { eachEngine() };
    auto program = Program {};
    program.statements = {
        program.of("print", { program.text("a") }),
        program.of("Markdown.render", { program.of("markdown", { program.text("# b") }) }),
        program.of("Env.set", { program.text("NAME"), program.text("value") }),
        program.of("Env.set", { program.text("A=B"), program.text("value") }),
    };
    program.print(program.of("env", { program.text("NAME") }));
    program.print(program.add(
        BuiltinExpr { .target = program.builtin("args", program.list(program.str), 0), .typeArguments = {} },
        program.list(program.str)));
    CHECK(machine.run(program) == "completed");
    CHECK(machine.host.output == "a# b\nSome \"value\"\n[\"first\"; \"second\"]\n");
    CHECK(machine.host.errors.ends_with("\n"));
    CHECK(machine.host.errors.contains("A=B"));
}

TEST_CASE("Library.open_files_live_on_in_a_session")
{
    auto machine = Machine { eachEngine() };
    // As `let manual file = File.open "file" "r"` at a prompt, and a completer.
    auto opening = Program { FileKind::Module, "Opening.endo" };
    auto const type = opening.typeOf("result<FileHandle, str>");
    auto const file = opening.value("file", type);
    auto const nothing = opening.listOf(opening.typeOf("Completion"), {});
    auto const completer = opening.lambda(
        { Program::param(0, opening.list(opening.str)), Program::param(1, opening.str) }, nothing);
    opening.statements = {
        opening.init(file, opening.of("File.open", { opening.text("file"), opening.text("r") })),
        opening.of("Completion.register", { opening.text("git"), completer }),
    };
    REQUIRE(machine.run(opening) == "completed");

    auto const* const kept = machine.session.completer("git");
    REQUIRE(kept != nullptr);
    CHECK(machine.session
              .call<std::vector<natives::Completion>>(
                  *kept, std::chrono::seconds { 10 }, std::vector<std::string> {}, std::string {})
              .has_value());

    auto reading = Program {};
    auto const target = ImportRef { .module = "Opening", .name = "file" };
    auto const imported = reading.typeOf("result<FileHandle, str>");
    reading.tree.useModule("Opening");
    reading.tree.useFunction({ .target = target, .type = imported, .arity = 0, .generics = {}, .marks = {} });
    reading.printOk(reading.add(ImportExpr { .target = target, .typeArguments = {} }, imported),
                    [&](ExprId handle) { return reading.of("File.readLine", { handle }); });
    CHECK(machine.run(reading) == "completed");
    CHECK(machine.host.output == "Ok Some \"one\"\n");

    // A kept function that traps closes only the file that it has opened itself, which has the number 2.
    auto keeping = Program {};
    auto const large = keeping.of("repeat", { keeping.integer("1099511627776"), keeping.text("a") });
    auto const failing = keeping.lambda(
        { Program::param(0, keeping.list(keeping.str)), Program::param(1, keeping.str) },
        keeping.block({ keeping.let(2, keeping.of("File.open", { keeping.text("file"), keeping.text("r") })),
                        keeping.let(3, large),
                        keeping.listOf(keeping.typeOf("Completion"), {}) }));
    keeping.statements = { keeping.of("Completion.register", { keeping.text("fails"), failing }) };
    REQUIRE(machine.run(keeping) == "completed");
    auto const trapped =
        machine.session.call<std::vector<natives::Completion>>(*machine.session.completer("fails"),
                                                               std::chrono::seconds { 10 },
                                                               std::vector<std::string> {},
                                                               std::string {});
    REQUIRE(trapped.has_value());
    CHECK(text(trapped->ending) == "out of memory");
    CHECK(machine.system.library.files.readLine(1));
    CHECK_FALSE(machine.system.library.files.readLine(2));

    // Neither does any other program that traps close what an earlier one has opened.
    auto trapping = Program {};
    trapping.print(trapping.of("repeat", { trapping.integer("1099511627776"), trapping.text("a") }));
    REQUIRE(machine.run(trapping) == "out of memory");
    CHECK(machine.system.library.files.readLine(1));
}

TEST_CASE("Library.kept_functions")
{
    auto machine = Machine { eachEngine() };
    CHECK(machine.session.completer("git") == nullptr);
    {
        // Suggests the start of the last argument in upper case, and fails for an empty one.
        auto program = Program {};
        auto const start = [&] {
            return program.local(1, program.str);
        };
        auto const count = program.node(ArithExpr { ArithOp::Div },
                                        program.i64,
                                        { program.integer("1"), program.of("byte_length", { start() }) });
        auto const text =
            program.of("join", { program.text(" "), program.local(0, program.list(program.str)) });
        auto const suggestion =
            program.of("Completion.detailed",
                       { program.of("toUpper", { start() }), text, program.of("toText", { count }) });
        auto const completer =
            program.lambda({ Program::param(0, program.list(program.str)), Program::param(1, program.str) },
                           program.listOf(program.tree.expr(suggestion).type, { suggestion }));
        program.statements.push_back(program.of("Completion.register", { program.text("git"), completer }));
        REQUIRE(machine.run(program) == "completed");
    }

    auto const* const completer = machine.session.completer("git");
    REQUIRE(completer != nullptr);
    using Suggestions = std::vector<natives::Completion>;
    auto const complete = [&](std::string const& start) {
        return machine.session.call<Suggestions>(
            *completer, std::chrono::seconds { 10 }, std::vector<std::string> { "commit", "-m" }, start);
    };
    auto const called = complete("ab");
    REQUIRE(called.has_value());
    CHECK(text(called->ending) == "completed");
    CHECK((called->value == Suggestions { { .text = "AB", .description = "commit -m", .detail = "0" } }));

    auto const failed = complete("");
    REQUIRE(failed.has_value());
    CHECK(text(failed->ending) == "divisionByZero");
    CHECK_FALSE(failed->value.has_value());
}

TEST_CASE("Library.numbers")
{
    using enum Primitive;
    auto const call = [](std::string const& name, Primitive type, std::vector<std::string> const& values) {
        return [=](Program& p) {
            return p.of(name, values | std::views::transform([&](std::string const& it) {
                                  return p.number(type, it);
                              }) | std::ranges::to<std::vector>());
        };
    };
    auto const ofList = [](std::string const& name, Primitive type, std::vector<std::string> const& values) {
        return [=](Program& p) {
            return p.of(
                name,
                { p.listOf(p.primitive(type), values | std::views::transform([&](std::string const& it) {
                                                  return p.number(type, it);
                                              }) | std::ranges::to<std::vector>()) });
        };
    };
    auto const least = std::string { "-9223372036854775808" };
    auto const most = std::string { "9223372036854775807" };
    auto const mostUnsigned = std::string { "18446744073709551615" };
    auto machine = Machine { eachEngine() };
    checkPrinted(
        machine,
        {
            { .build = call("checkedAdd", I8, { "100", "27" }), .expected = "Some 127" },
            { .build = call("checkedAdd", I8, { "100", "28" }), .expected = "None" },
            { .build = call("checkedSub", U64, { "1", "2" }), .expected = "None" },
            { .build = call("checkedMul", I64, { most, "2" }), .expected = "None" },
            { .build = call("checkedDiv", I32, { "1", "0" }), .expected = "None" },
            { .build = call("checkedDiv", I64, { least, "-1" }), .expected = "None" },
            { .build = call("checkedMod", I32, { "-7", "2" }), .expected = "Some -1" },
            { .build = call("checkedNeg", I16, { "-32768" }), .expected = "None" },
            { .build = call("checkedPow", I32, { "2", "-1" }), .expected = "None" },
            { .build = call("checkedPow", I32, { "2", "30" }), .expected = "Some 1073741824" },

            { .build = call("wrappingAdd", I8, { "100", "28" }), .expected = "-128" },
            { .build = call("wrappingSub", U8, { "0", "1" }), .expected = "255" },
            { .build = call("wrappingMul", I64, { most, "2" }), .expected = "-2" },
            { .build = call("wrappingDiv", I8, { "-128", "-1" }), .expected = "-128" },
            { .build = call("wrappingDiv", I64, { least, "-1" }), .expected = least },
            { .build = call("wrappingNeg", U32, { "1" }), .expected = "4294967295" },
            { .build = call("wrappingPow", U8, { "3", "6" }), .expected = "217" },

            { .build = call("saturatingAdd", I8, { "-100", "-100" }), .expected = "-128" },
            { .build = call("saturatingAdd", U64, { mostUnsigned, "1" }), .expected = mostUnsigned },
            { .build = call("saturatingSub", U8, { "0", "1" }), .expected = "0" },
            { .build = call("saturatingSub", I64, { most, "-1" }), .expected = most },
            { .build = call("saturatingMul", I64, { least, "2" }), .expected = least },
            { .build = call("saturatingDiv", I32, { "-2147483648", "-1" }), .expected = "2147483647" },
            { .build = call("saturatingNeg", I8, { "-128" }), .expected = "127" },
            { .build = call("saturatingNeg", U8, { "1" }), .expected = "0" },
            { .build = call("saturatingPow", I8, { "-2", "9" }), .expected = "-128" },

            { .build = call("tryU8", F64, { "255.9" }), .expected = "Some 255" },
            { .build = call("tryU8", I64, { "-1" }), .expected = "None" },
            { .build = call("tryI64", U64, { mostUnsigned }), .expected = "None" },
            { .build = call("tryI64", U8, { "7" }), .expected = "Some 7" },
            { .build = call("tryI32", BigInt, { "2147483648" }), .expected = "None" },
            { .build = call("tryBigint", I64, { least }), .expected = "Some " + least },
            { .build =
                  [](Program& p) {
                      auto const infinite = p.of("saturatingAdd", { p.integer(), p.integer() });
                      return p.of(
                          "tryBigint",
                          { p.node(ArithExpr { ArithOp::Div },
                                   p.f64,
                                   { p.node(ConvertExpr {}, p.f64, { infinite }), p.number(F64, "0") }) });
                  },
              .expected = "None" },

            { .build = call("abs", I8, { "-127" }), .expected = "127" },
            { .build = call("abs", I16, { "5" }), .expected = "5" },
            { .build = call("abs", I32, { "-2147483647" }), .expected = "2147483647" },
            { .build = call("abs", I64, { "-9223372036854775807" }), .expected = most },
            { .build = call("abs", U8, { "255" }), .expected = "255" },
            { .build = call("abs", U64, { mostUnsigned }), .expected = mostUnsigned },
            { .build = call("abs", F64, { "-0.5" }), .expected = "0.5" },
            { .build = call("abs", F64, { "-0.0" }), .expected = "0.0" },
            { .build = call("abs", F32, { "-1.5" }), .expected = "1.5" },
            { .build = call("abs", BigInt, { least }), .expected = "9223372036854775808" },
            { .build = call("abs", BigInt, { "7" }), .expected = "7" },
            { .build = call("abs", BigInt, { "0" }), .expected = "0" },

            // Only the sum of all has to fit.
            { .build = ofList("sum", I8, { "127", "1", "-1" }), .expected = "127" },
            { .build = ofList("sum", I64, { most, "1", "-2" }), .expected = "9223372036854775806" },
            { .build = ofList("sum", F64, { "0.1", "0.2" }), .expected = "0.30000000000000004" },
            { .build = ofList("sum", F32, {}), .expected = "0.0" },
            { .build = ofList("sum", BigInt, { most, "1" }), .expected = "9223372036854775808" },
            { .build = ofList("checkedSum", U64, { mostUnsigned, "1" }), .expected = "None" },
            { .build = ofList("checkedSum", I64, { least, "-1" }), .expected = "None" },

            { .build = call("rangeStep", U8, { "250", "2", "255" }), .expected = "[250; 252; 254]" },
            { .build = call("rangeStep", I64, { "1", "-3", "-5" }), .expected = "[1; -2; -5]" },
            { .build = call("rangeStep", I64, { least, most, most }),
              .expected = "[" + least + "; -1; 9223372036854775806]" },
            { .build = call("rangeStep", I64, { "1", "1", "0" }), .expected = "[]" },
            { .build = call("rangeStep", I64, { "1", "0", "1" }), .expected = "[]" },

            { .build = call("Size.fromTB", I64, { "2" }), .expected = "2 TB" },
            { .build = call("TimeSpan.fromDays", I64, { "-1" }), .expected = "-1d" },
        });
}

TEST_CASE("Library.abs_that_does_not_fit")
{
    auto const [type, least] = GENERATE(table<Primitive, std::string_view>({
        { Primitive::I8, "-128" },
        { Primitive::I16, "-32768" },
        { Primitive::I32, "-2147483648" },
        { Primitive::I64, "-9223372036854775808" },
    }));
    CAPTURE(least);
    auto machine = Machine { eachEngine() };
    auto program = Program {};
    program.print(program.of("abs", { program.number(type, std::string { least }) }));
    CHECK(machine.run(program) == "overflow");
}

TEST_CASE("Library.sum_that_does_not_fit")
{
    auto machine = Machine { eachEngine() };
    auto program = Program {};
    auto const elements = { program.number(Primitive::U8, "255"), program.number(Primitive::U8, "1") };
    program.print(program.of("sum", { program.listOf(program.u8, elements) }));
    CHECK(machine.run(program) == "overflow");
}
