// SPDX-License-Identifier: Apache-2.0
#include <core/Clock.hpp>
#include <core/Overloaded.hpp>
#include <core/platform/Clock.hpp>
#include <core/platform/NativeFileSystem.hpp>
#include <core/platform/testing/TestProcessEnvironment.hpp>
#include <core/platform/testing/TestWorkingDirectory.hpp>
#include <core/testing/ScopedTempDir.hpp>
#include <core/tui/ClipboardWriter.hpp>
#include <core/tui/GenericSyntaxHighlighter.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_container_properties.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <catch2/reporters/catch_reporter_event_listener.hpp>
#include <catch2/reporters/catch_reporter_registrars.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <ranges>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <fcntl.h>

#include <codegen/Builtins.hpp>
#include <codegen/Compiler.hpp>
#include <codegen/Lowering.hpp>
#include <codegen/ModuleBuilder.hpp>
#include <codegen/Objects.hpp>
#include <codegen/RuntimeTypes.hpp>
#include <commands/Jobs.hpp>
#include <commands/PipeSupport.hpp>
#include <commands/Pipeline.hpp>
#include <commands/PromptCommands.hpp>
#include <commands/SystemText.hpp>
#include <commands/TestServices.hpp>
#include <isoline/Features.hpp>
#include <isoline/binary/Decoder.hpp>
#include <isoline/binary/Encoder.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/binary/NameSection.hpp>
#include <isoline/binary/Opcode.hpp>
#include <platform/PosixCompat.hpp>
#include <platform/Streams.hpp>
#include <platform/testing/MockProcessProvider.hpp>
#include <runtime/Host.hpp>
#include <runtime/ModuleOrder.hpp>
#include <runtime/RuntimeModule.hpp>
#include <runtime/Session.hpp>
#include <runtime/ShellProperties.hpp>
#include <runtime/TestLibrary.hpp>
#include <runtime/ValueDisplay.hpp>
#include <typedtree/TestTree.hpp>
#include <typedtree/Text.hpp>
#include <typedtree/Tree.hpp>
#include <typedtree/Validator.hpp>

/// Compiles trees and runs them. Those written by hand are the files of tests-trees/; those here are
/// generated from tables, or are about more than what a program does.

using namespace endo::codegen;
using namespace endo::typedtree;

namespace commands = endo::commands;
namespace fs = std::filesystem;
namespace runtime = endo::runtime;

using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::IsEmpty;
using Catch::Matchers::StartsWith;
using runtime::Completed;
using runtime::Failure;

namespace
{

using enum Primitive;
using enum ArithOp;
using enum CompareOp;
using enum MarkKind;

/// Collects what programs print, and presses Ctrl-C when it is told to.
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
        if (onFlush)
            onFlush();
        return endo::platform::WriteResult::Complete;
    }

    [[nodiscard]] runtime::CtrlC takeInterrupt() noexcept override
    {
        auto const question = questions++;
        return question < interrupts.size() ? interrupts[question] : runtime::CtrlC::NotPressed;
    }

    /// Prepares for the next program.
    /// @param answers What to answer it when it asks for Ctrl-C, in order; after that, that nobody pressed
    /// it.
    void reset(std::vector<runtime::CtrlC> answers = {})
    {
        output.clear();
        errors.clear();
        interrupts = std::move(answers);
        questions = 0;
    }

    std::string output;
    std::string errors;
    std::vector<runtime::CtrlC> interrupts;
    std::size_t questions = 0;     ///< How often the program asked for Ctrl-C.
    std::function<void()> onFlush; ///< Writes `output` and `errors` to where commands write.
};

/// Notes what the commands of the prompt ask for.
class NotingShell final: public commands::PromptCommands
{
  public:
    [[nodiscard]] std::expected<std::string, commands::CommandError> run(
        commands::PromptRequest request,
        std::span<commands::CommandWord const> /*arguments*/,
        commands::OutputPlace /*place*/) override
    {
        ++requests;
        return std::format("request {}\n", std::to_underlying(request));
    }

    void setUserVariable(std::string_view /*name*/, std::string_view /*value*/) override { ++requests; }

    int requests = 0;
};

/// Where the commands of trees run: in a directory of their own, which is also the home directory of the
/// user. The only external program they find is `endo-test-program`. Their streams are files.
class Surroundings
{
  public:
    Surroundings()
    {
        fs::create_directory(_work);
        commands::ignoreClosedPipes();
    }

    ~Surroundings()
    {
        for (auto const handle: { _input, _output.handle, _errors.handle })
            commands::testing::nativeProcesses().closeHandle(handle);
    }

    Surroundings(Surroundings const&) = delete;
    Surroundings(Surroundings&&) = delete;
    Surroundings& operator=(Surroundings const&) = delete;
    Surroundings& operator=(Surroundings&&) = delete;

    /// What a session needs to run commands here.
    [[nodiscard]] commands::Services services()
    {
        return {
            .files = _files,
            .workingDirectory = _workingDirectory,
            .environment = _environment,
            .processes = commands::testing::nativeProcesses(),
            .processList = _processList,
            .system = _system,
            .highlighters = _highlighters,
            .makeClipboard =
                [] {
                    return core::tui::ClipboardWriter { [] -> core::tui::TerminalChannelResult {
                                                           return std::unexpected(
                                                               core::tui::TerminalChannelError::NoTerminal);
                                                       },
                                                        core::platform::defaultSteadyClock() };
                },
            .endoProgram = ENDO_TEST_PROGRAM,
            .standard = { .input = _input, .output = _output.handle, .errors = _errors.handle },
            .captureLimit = 100'000,
            .takeInterrupt = {},
            .jobs = &_jobs,
            .promptCommands = &shell,
        };
    }

    NotingShell shell; ///< What answers the commands of the prompt.

    /// @return The text of the variable HOME, which a tree can unset.
    [[nodiscard]] std::optional<std::string> home() const { return _environment.get("HOME"); }

    /// Waits for all jobs and forgets them.
    void finishJobs()
    {
        std::ignore = _jobs.waitForAll({ .take = [] { return commands::Interrupt::None; }, .note = {} });
        std::ignore = _jobs.takeNews();
    }

    /// Checks that a command runs in the background, and waits for it.
    /// @param text The command, whose program prints `done` at its end.
    void checkJob(std::string const& text)
    {
        auto const jobs = _jobs.list();
        REQUIRE(jobs.size() == 1);
        CHECK(jobs.front().text == text);
        CHECK(jobs.front().state == commands::JobState::Running);
        auto const ended =
            _jobs.wait(jobs.front().number, { .take = [] { return commands::Interrupt::None; }, .note = {} });
        CHECK(std::holds_alternative<std::string>(ended));
        CHECK(takeOutput() == "done\n");
    }

    /// Deletes the files that commands made, and sets the variable back that a tree unsets.
    void clean()
    {
        REQUIRE(_environment.set("HOME", commands::fromSystemPath(_work)));
        for (auto const& entry: fs::directory_iterator { _work })
            fs::remove_all(entry.path());
    }

    /// @return The absolute path of a file, which clean() deletes.
    [[nodiscard]] fs::path pathOf(std::string_view name) const { return _work / name; }

    /// Writes what the program printed to where commands write.
    void append(std::string const& output, std::string const& errors) const
    {
        CHECK(endo::platform::writeAll(_output.handle, output) == endo::platform::WriteResult::Complete);
        CHECK(endo::platform::writeAll(_errors.handle, errors) == endo::platform::WriteResult::Complete);
    }

    /// Makes a file, which clean() deletes.
    /// @return Its absolute path.
    [[nodiscard]] std::string write(std::string_view name, std::string const& content) const
    {
        REQUIRE(_files.writeFile(_work / name, content));
        return commands::fromSystemPath(_work / name);
    }

    /// What was written since the last time.
    [[nodiscard]] std::string takeOutput() { return take(_output); }

    [[nodiscard]] std::string takeErrors() { return take(_errors); }

  private:
    /// A file that is written to.
    struct Written
    {
        fs::path path;
        core::platform::NativeHandle handle = core::platform::InvalidHandle;
        std::size_t taken = 0; ///< How much of it was looked at already.
    };

    /// Makes a file and opens it.
    [[nodiscard]] static core::platform::NativeHandle open(fs::path const& path, int flags)
    {
        auto const handle = commands::testing::nativeProcesses().openFile(path, flags | O_CREAT);
        REQUIRE(handle.has_value());
        return *handle;
    }

    [[nodiscard]] Written written(std::string_view name) const
    {
        auto const path = _directory / name;
        return { .path = path, .handle = open(path, O_WRONLY | O_APPEND) };
    }

    [[nodiscard]] std::string take(Written& file) const
    {
        auto const content = _files.readFile(file.path);
        REQUIRE(content.has_value());
        return content->substr(std::exchange(file.taken, content->size()));
    }

    core::testing::ScopedTempDir _directory { "endo_trees" };
    fs::path _work = _directory / "work";
    core::platform::NativeFileSystem _files;
    core::platform::testing::TestWorkingDirectory _workingDirectory { _work.string() };
    core::platform::testing::TestProcessEnvironment _environment { {
        { "HOME", commands::fromSystemPath(_work) },
        { "PATH", commands::fromSystemPath(fs::path { ENDO_TEST_PROGRAM }.parent_path()) },
    } };
    endo::platform::testing::MockProcessProvider _processList;
    commands::testing::FixedSystem _system;
    core::tui::SyntaxHighlighterRegistry _highlighters;
    commands::Jobs _jobs { commands::testing::nativeProcesses(), nullptr };
    core::platform::NativeHandle _input = open(_directory / "input", O_RDONLY);
    Written _output = written("output");
    Written _errors = written("errors");
};

/// A program under construction. Every expression added with node() has a range of its own and the marks it
/// needs.
struct Program: test::TestTree
{
    using TestTree::TestTree;

    uint32_t lastLine = 0;
    std::vector<ExprId> statements;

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
            case Str: return node(StringExpr { text }, id);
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

    /// As println(), for the end of a function, where every call is a tail call.
    ExprId printlnAtEnd(ExprId value)
    {
        return node(CallDirectExpr { .target = use("println", fun({ variable(0) }, unit), 1),
                                     .typeArguments = { tree.expr(value).type },
                                     .position = CallPosition::Tail },
                    unit,
                    { value });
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
                          [](runtime::RuntimeFailure const& failure) { return failure.message; },
                          [](runtime::Failed const& failed) {
                              return std::format("failed {}: {}", failed.code, failed.message);
                          },
                          [](runtime::Exited const& exited) { return std::format("exit {}", exited.code); },
                          [](runtime::Cancelled const&) { return std::string { "cancelled" }; },
                          [](runtime::NobodyReads const&) { return std::string { "nobody reads" }; },
                          [](runtime::LimitReached const&) { return std::string { "limit reached" }; },
                          [](runtime::Abandoned const& abandoned) { return abandoned.reason; },
                      },
                      ending);
}

/// Compiles a program after checking that its tree is valid.
CompiledModule compiled(Program& program)
{
    program.main(program.statements);
    CHECK_THAT(program.messages(), IsEmpty());
    auto module = compile(program.tree, {});
    INFO((module ? std::string {} : module.error().message));
    REQUIRE(module.has_value());
    return *std::move(module);
}

/// The time of the system. It can stand still until a file is there, so that a time limit begins only then.
class HeldClock final: public core::IClock
{
  public:
    /// Lets the time stand still from now on.
    /// @param file Until this file is there; empty to let it go on at once.
    void holdUntil(fs::path file)
    {
        _start = core::defaultSteadyClock().now();
        _file = std::move(file);
    }

    [[nodiscard]] core::SteadyTimePoint now() const noexcept override
    {
        auto error = std::error_code {};
        return _file.empty() || fs::exists(_file, error) ? core::defaultSteadyClock().now() : _start;
    }

  private:
    fs::path _file;
    core::SteadyTimePoint _start;
};

/// One way to run trees.
struct Setup
{
    std::string_view name;
    runtime::EngineKind engine;
    runtime::GarbageCollection collectGarbage;
};

/// Both engines. The compiled one also collects garbage at every call of the host.
constexpr auto Setups = std::to_array<Setup>({
    { .name = "compiled",
      .engine = runtime::EngineKind::Compiled,
      .collectGarbage = runtime::GarbageCollection::AtHostCalls },
    { .name = "interpreter",
      .engine = runtime::EngineKind::Interpreter,
      .collectGarbage = runtime::GarbageCollection::WhenNeeded },
});

/// For trees that run long: in the interpreter they take minutes, and so they do if garbage is collected at
/// each of their thousands of questions for Ctrl-C.
constexpr auto CompiledOnly = std::array { Setup {
    .name = "compiled, long",
    .engine = runtime::EngineKind::Compiled,
    .collectGarbage = runtime::GarbageCollection::WhenNeeded,
} };

/// Keeps the properties that programs set, and prints them.
class TestProperties final: public runtime::ShellProperties
{
  public:
    explicit TestProperties(TestHost& host) noexcept: _host { host } {}

    [[nodiscard]] runtime::PropertyChange set(std::string_view name,
                                              runtime::PropertyValue const& value) noexcept override
    {
        auto const text =
            std::visit(core::Overloaded {
                           [](bool flag) { return std::format("bool {}", flag); },
                           [](int64_t number) { return std::format("i64 {}", number); },
                           [](runtime::PropertyCase const& it) { return std::format("case {}", it.number); },
                           [](std::string const& it) { return std::format("str {}", it); },
                       },
                       value);
        _host.output += std::format("{} is {}\n", name, text);
        _values.insert_or_assign(std::string { name }, value);
        return runtime::PropertyChange::Made;
    }

    [[nodiscard]] std::optional<runtime::PropertyValue> get(std::string_view name) noexcept override
    {
        auto const found = _values.find(name);
        return found != _values.end() ? std::optional { found->second } : std::nullopt;
    }

  private:
    TestHost& _host;
    std::map<std::string, runtime::PropertyValue, std::less<>> _values;
};

/// Prints what it is to show, with all that belongs to it.
class TestDisplay final: public runtime::ValueDisplay
{
  public:
    explicit TestDisplay(TestHost& host) noexcept: _host { host } {}

    [[nodiscard]] endo::platform::WriteResult table(runtime::Table const& table) noexcept override
    {
        // In the order of ColumnKind.
        constexpr auto Kinds = std::array { "Text", "Number", "Size", "Time", "Mode", "Bool" };
        auto text = std::string { "table:" };
        for (auto const& column: table.columns)
            text += std::format("{} {} {}",
                                &column == &table.columns.front() ? "" : ",",
                                column.name,
                                Kinds.at(std::to_underlying(column.kind)));
        for (auto const& row: table.rows)
        {
            text += "\n";
            for (auto const& cell: row.cells)
                text += (&cell == &row.cells.front() ? "" : "|") + cell;
            if (row.file)
                text += std::format(" {}{}{}{} mode {}",
                                    row.file->path,
                                    row.file->target,
                                    row.file->isDirectory ? " directory" : "",
                                    row.file->isSymlink ? " link" : "",
                                    row.file->mode);
        }
        return _host.write(runtime::Stream::Output, text + "\n");
    }

    [[nodiscard]] endo::platform::WriteResult markdown(std::string_view content) noexcept override
    {
        return _host.write(runtime::Stream::Output, std::format("markdown: {}\n", content));
    }

    [[nodiscard]] endo::platform::WriteResult text(std::string_view text) noexcept override
    {
        return _host.write(runtime::Stream::Output, std::format("text: {}\n", text));
    }

  private:
    TestHost& _host;
};

/// A session with a host of its own.
struct Machine
{
    explicit Machine(Setup const& setup)
    {
        auto created = runtime::Session::create(
            {
                .engine = setup.engine,
                .collectGarbage = setup.collectGarbage,
                .library = &system.library,
                .clock = &clock,
                .commands = surroundings.services(),
                .properties = &properties,
                .display = &display,
            },
            host);
        INFO((created ? std::string {} : created.error()));
        REQUIRE(created.has_value());
        session.emplace(*std::move(created));
        host.onFlush = [this] {
            surroundings.append(std::exchange(host.output, {}), std::exchange(host.errors, {}));
            hasFlushed = true;
        };
    }

    /// Prepares for the next program. See TestHost::reset().
    void reset(std::vector<runtime::CtrlC> answers = {})
    {
        host.reset(std::move(answers));
        surroundings.clean();
    }

    /// Runs a module. Afterwards the host has all that it and its commands wrote, in the order they did.
    std::expected<runtime::Ending, std::string> runWithCommands(CompiledModule const& module)
    {
        auto ending = session->run(module);
        if (std::exchange(hasFlushed, false))
        {
            host.output.insert(0, surroundings.takeOutput());
            host.errors.insert(0, surroundings.takeErrors());
        }
        return ending;
    }

    /// Runs a module and compares what it does.
    void run(CompiledModule const& module, Expected const& expected)
    {
        host.reset();
        auto const ending = session->run(module);
        INFO((ending ? std::string {} : ending.error()));
        REQUIRE(ending.has_value());
        CHECK(host.output == expected.output);
        CHECK(host.errors.empty());
        CHECK(describe(*ending) == describe(expected.ending));
        CHECK(*ending == expected.ending);
    }

    Surroundings surroundings;
    runtime::testing::TestLibrary system { &commands::testing::nativeProcesses() };
    TestHost host;
    TestProperties properties { host };
    TestDisplay display { host };
    HeldClock clock;         ///< Measures the time limit of calls.
    bool hasFlushed = false; ///< Whether something was written to the files of the surroundings.
    std::optional<runtime::Session> session;
};

/// The sessions created so far, by the name of their setup.
std::map<std::string_view, Machine>& machines()
{
    static auto all = std::map<std::string_view, Machine> {};
    return all;
}

/// The session of a setup. All tests share it, as creating a compiled one takes longer than running most
/// trees; so modules that have a name need one that no other tree uses.
Machine& machineFor(Setup const& setup)
{
    return machines().try_emplace(setup.name, setup).first->second;
}

/// Destroys the sessions after the last test. At the exit of the process it would be too late: Isoline's own
/// static objects, which they need, are gone by then.
class DestroyMachines final: public Catch::EventListenerBase
{
  public:
    using EventListenerBase::EventListenerBase;

    void testRunEnded(Catch::TestRunStats const& /*stats*/) override { machines().clear(); }
};
CATCH_REGISTER_LISTENER(DestroyMachines)

/// Compiles and runs trees that only compute, on both engines.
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
        auto& machine = machineFor(setup);
        for (auto const& [name, module, expected]: prepared)
        {
            INFO(setup.name << ": " << name);
            machine.run(module, expected);
        }
    }
}

/// An expression and its value as text, or a statement and what it prints.
struct Printed
{
    std::string name;                      ///< What it is, for messages.
    std::function<ExprId(Program&)> build; ///< Builds it.
    std::string text;                      ///< The text, one line.
};

/// Runs many statements that print one line each in one program.
/// @param rows The statements.
void runPrinting(std::vector<Printed> const& rows)
{
    auto program = Program {};
    for (auto const& row: rows)
        program.statements.push_back(row.build(program));
    auto const module = compiled(program);
    for (auto const& setup: Setups)
    {
        INFO(setup.name);
        auto& machine = machineFor(setup);
        machine.host.reset();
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
        CHECK(machine.host.errors.empty());
    }
}

/// Prints the values of many expressions in one program.
/// @param rows The expressions.
void runPrinted(std::vector<Printed> rows)
{
    for (auto& row: rows)
        row.build = [build = std::move(row.build)](Program& program) {
            return program.println(build(program));
        };
    runPrinting(rows);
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

// ---- The files of tests-trees/

namespace
{

constexpr auto TreesFolder = std::string_view { ENDO_TREES_FOLDER };

std::string textOf(SourceRange const& range)
{
    return std::format("@{}:{}-{}:{}", range.line, range.column, range.endLine, range.endColumn);
}

/// The functions of a compiled module, read back from its bytes.
wasm::Module decodedModule(CompiledModule const& module)
{
    auto decoded = wasm::decodeModule(module.bytes, isoline::FeatureSet::wasm3());
    REQUIRE(decoded.has_value());
    return *std::move(decoded);
}

/// How many instructions with one of @p opcodes the functions of @p module have.
std::ptrdiff_t countOf(wasm::Module const& module, std::initializer_list<wasm::Opcode> opcodes)
{
    auto count = std::ptrdiff_t { 0 };
    for (auto const& function: module.code)
        count += std::ranges::count_if(function.body, [&](wasm::Instruction const& instruction) {
            return std::ranges::contains(opcodes, instruction.opcode);
        });
    return count;
}

/// The index of what @p module imports from the runtime module as @p name, among imports of its kind.
std::optional<uint32_t> importedAs(wasm::Module const& module, wasm::ExternKind kind, std::string_view name)
{
    auto index = uint32_t { 0 };
    for (auto const& import: module.imports)
        if (import.kind == kind)
        {
            if (import.name == name)
                return index;
            ++index;
        }
    return std::nullopt;
}

/// The instructions of loops in @p module that leave the countdown in its local although others need it: it
/// has to be written back right before every call and throw, and to be loaded again right after a call that
/// returns.
std::vector<std::string> forgottenCountdowns(wasm::Module const& module)
{
    using enum wasm::Opcode;
    auto forgotten = std::vector<std::string> {};
    auto const countdown = importedAs(module, wasm::ExternKind::Global, "countdown");
    auto const check = importedAs(module, wasm::ExternKind::Func, "check");
    for (auto const& [number, function]: std::views::enumerate(module.code))
    {
        auto constructs = std::vector<wasm::Opcode> {};
        auto const accesses = [&](std::ptrdiff_t position, wasm::Opcode access) {
            auto const& instruction = function.body.at(static_cast<std::size_t>(position));
            return instruction.opcode == access && countdown && instruction.a == *countdown;
        };
        for (auto const& [position, instruction]: std::views::enumerate(function.body))
        {
            auto const opcode = instruction.opcode;
            if (opcode == Block || opcode == Loop || opcode == If || opcode == TryTable)
                constructs.push_back(opcode);
            if (opcode == End && !constructs.empty())
                constructs.pop_back();
            if (!std::ranges::contains(constructs, Loop))
                continue;
            auto const returns = opcode == Call || opcode == CallRef || opcode == CallIndirect;
            auto const leaves = opcode == Throw || opcode == ThrowRef || opcode == Return
                                || opcode == ReturnCall || opcode == ReturnCallRef
                                || opcode == ReturnCallIndirect;
            // `check` sets the countdown anew, whatever it was.
            auto const asks = opcode == Call && check && instruction.a == *check;
            if ((leaves || (returns && !asks)) && !accesses(position - 1, GlobalSet))
                forgotten.push_back(std::format("function {}, before {}", number, position));
            if (returns && !accesses(position + 1, GlobalGet))
                forgotten.push_back(std::format("function {}, after {}", number, position));
        }
    }
    return forgotten;
}

/// Whether Ctrl-C is to end a program.
enum class Cancellation : uint8_t
{
    No,
    Yes,
};

/// Reads a list of words, such as numbers, up to the end of @p text.
template <typename Word>
std::vector<Word> wordsOf(std::string const& text)
{
    auto stream = std::istringstream { text };
    auto words = std::views::istream<Word>(stream) | std::ranges::to<std::vector>();
    REQUIRE(stream.eof());
    return words;
}

/// What the comment lines at the top of a file say.
struct Expectations
{
    std::string output;          ///< `expect`: a line of output each.
    std::string errors;          ///< `expect-error-output`: a line of errors each.
    std::string refusal;         ///< `expect-refused`: why the session does not run the module; else empty.
    std::optional<int> exitCode; ///< `expect-exit`: the code the program ends itself with.
    std::optional<std::string> failure;   ///< `expect-failure`: file, kind of mark and range, or a message.
    std::optional<std::string> abandoned; ///< `expect-abandoned`: the reason, a trap.
    std::optional<std::string> failed;    ///< `expect-failed`: exit code and message of a prompt command.
    std::vector<uint32_t> definitions;    ///< `expect-definitions`: what counts after a prompt command.
    int lastExitCode = 0;                 ///< `last-exit-code`: what `$?` is.
    std::string closing = "completed";    ///< `expect-close`: how closing that ends.
    std::string dropped;                  ///< `expect-dropped`: the message that no ending has.
    std::vector<runtime::DefinitionName> released; ///< `release-before`: a prompt command and names of it.
    std::optional<std::string> job;                ///< `expect-job`: the command that runs in the background.
    std::string
        closeBefore; ///< `close-before`: the prompt command whose resources are closed first; or empty.
    Cancellation cancellation = Cancellation::No; ///< `expect-cancelled`: Ctrl-C ends the program.
    std::vector<runtime::CtrlC> interrupts;       ///< `interrupts`: what TestHost::reset() takes.
    std::optional<std::size_t> questions;         ///< `expect-questions`: how often it asks for Ctrl-C.
    std::span<Setup const> setups = Setups;       ///< `compiled-only`: without the interpreter.
    std::string compileError; ///< `expect-compile-error`: the message, and the range if any; else empty.
    ProofTable proofs;        ///< `proven`: the numbers of the proven marks.
};

/// A directive: what it is called, and what it does with the text after its name.
struct Directive
{
    std::string_view name;
    void (*apply)(Expectations&, std::string const& text);
};

constexpr auto Directives = std::to_array<Directive>({
    { .name = "expect",
      .apply = [](Expectations& all, std::string const& text) { all.output += text + "\n"; } },
    { .name = "expect-error-output",
      .apply = [](Expectations& all, std::string const& text) { all.errors += text + "\n"; } },
    { .name = "expect-refused",
      .apply = [](Expectations& all, std::string const& text) { all.refusal = text; } },
    { .name = "expect-exit",
      .apply = [](Expectations& all, std::string const& text) { all.exitCode = wordsOf<int>(text).at(0); } },
    { .name = "expect-failure",
      .apply = [](Expectations& all, std::string const& text) { all.failure = text; } },
    { .name = "expect-failed",
      .apply = [](Expectations& all, std::string const& text) { all.failed = text; } },
    { .name = "expect-definitions",
      .apply = [](Expectations& all,
                  std::string const& text) { all.definitions = wordsOf<uint32_t>(text); } },
    { .name = "expect-close",
      .apply = [](Expectations& all, std::string const& text) { all.closing = text; } },
    { .name = "expect-dropped",
      .apply = [](Expectations& all, std::string const& text) { all.dropped = text; } },
    { .name = "expect-job", .apply = [](Expectations& all, std::string const& text) { all.job = text; } },
    { .name = "release-before",
      .apply =
          [](Expectations& all, std::string const& text) {
              auto const words = wordsOf<std::string>(text);
              for (auto const& name: words | std::views::drop(1))
                  all.released.push_back({ .session = words.front(), .name = name });
          } },
    { .name = "last-exit-code",
      .apply = [](Expectations& all,
                  std::string const& text) { all.lastExitCode = wordsOf<int>(text).at(0); } },
    { .name = "close-before",
      .apply = [](Expectations& all, std::string const& text) { all.closeBefore = text; } },
    { .name = "expect-abandoned",
      .apply = [](Expectations& all, std::string const& text) { all.abandoned = text; } },
    { .name = "compiled-only",
      .apply = [](Expectations& all, std::string const& /*text*/) { all.setups = CompiledOnly; } },
    { .name = "expect-compile-error",
      .apply = [](Expectations& all, std::string const& text) { all.compileError = text; } },
    { .name = "proven",
      .apply =
          [](Expectations& all, std::string const& text) {
              for (auto const number: wordsOf<uint32_t>(text))
                  all.proofs.emplace(MarkId { number }, MarkState::Proven);
          } },
    { .name = "interrupts",
      .apply =
          [](Expectations& all, std::string const& text) {
              for (auto const& answer: wordsOf<std::string>(text))
              {
                  REQUIRE((answer == "pressed" || answer == "not-pressed"));
                  all.interrupts.push_back(answer == "pressed" ? runtime::CtrlC::Pressed
                                                               : runtime::CtrlC::NotPressed);
              }
          } },
    { .name = "expect-cancelled",
      .apply = [](Expectations& all, std::string const& /*text*/) { all.cancellation = Cancellation::Yes; } },
    { .name = "expect-questions",
      .apply = [](Expectations& all,
                  std::string const& text) { all.questions = wordsOf<std::size_t>(text).at(0); } },
});

/// Reads the comment lines at the top of a file: `; name: text` is a directive, any other line describes the
/// tree.
Expectations readExpectations(std::string const& text)
{
    auto expectations = Expectations {};
    auto lines = std::istringstream { text };
    for (auto line = std::string {}; std::getline(lines, line) && line.starts_with(';');)
    {
        auto const colon = line.find(':');
        auto const name = std::string_view { line }.substr(0, colon);
        // A name is one word in lower case.
        if (colon == std::string::npos || !name.starts_with("; ")
            || name.substr(2).find_first_not_of("abcdefghijklmnopqrstuvwxyz-") != std::string_view::npos)
            continue;
        INFO(line);
        auto const directives = std::span { Directives };
        auto const directive = std::ranges::find(directives, name.substr(2), &Directive::name);
        REQUIRE(directive != directives.end());
        directive->apply(expectations, line.substr(std::min(colon + 2, line.size())));
    }
    return expectations;
}

/// A tree of tests-trees/ with what is expected of it.
struct TreeFile
{
    std::string name;
    Tree tree;
    Expectations expected;
};

TreeFile readTreeFile(fs::path const& path)
{
    auto file = std::ifstream { path, std::ios::binary };
    auto const text = std::string { std::istreambuf_iterator<char> { file }, {} };
    auto tree = fromText(text);
    INFO(path.string());
    INFO((tree ? std::string {}
               : std::format("line {}: {}", tree.error().front().line, tree.error().front().message)));
    REQUIRE(tree.has_value());
    return { .name = path.stem().string(), .tree = *std::move(tree), .expected = readExpectations(text) };
}

/// Compiles the trees at @p path, a file or a folder, and runs them in every setup. In a folder, the file
/// `order` names them all; a module that others import runs before them, wherever it stands.
///
/// With InterruptChecks::Everywhere they run in one setup only, and not at all if it matters to them how
/// often they ask for Ctrl-C.
void runTreeFiles(fs::path const& path, InterruptChecks interrupts = InterruptChecks::InLongRuns)
{
    auto const isSparse = interrupts == InterruptChecks::InLongRuns;
    auto files = std::vector<TreeFile> {};
    if (!fs::is_directory(path))
    {
        files.push_back(readTreeFile(path));
    }
    else
    {
        auto order = std::ifstream { path / "order" };
        for (auto const& name: std::views::istream<std::string>(order))
            files.push_back(readTreeFile(path / (name + ".tree")));
        // The file `order` and those it names.
        REQUIRE(!files.empty());
        REQUIRE(std::ranges::distance(fs::directory_iterator { path }) == std::ssize(files) + 1);
    }

    auto modules = std::vector<CompiledModule> {};
    auto expectations = std::vector<Expectations> {};
    for (auto& [name, tree, expected]: files)
    {
        INFO(name);
        if (!isSparse && (!expected.interrupts.empty() || expected.questions))
            return;
        auto module = compile(tree, expected.proofs, interrupts);
        auto error = std::string {};
        if (!module)
            error = module.error().range
                        ? std::format("{} {}", module.error().message, textOf(*module.error().range))
                        : module.error().message;
        CHECK(error == expected.compileError);
        if (!module)
            continue;
        if (isSparse)
            CHECK_THAT(forgottenCountdowns(decodedModule(*module)), IsEmpty());
        CHECK(std::ranges::none_of(module->positions,
                                   [](SourcePosition const& it) { return it.range == SourceRange {}; }));
        modules.push_back(*std::move(module));
        expectations.push_back(std::move(expected));
    }
    if (modules.empty())
        return;
    auto const order = runtime::initialisationOrder(modules);
    INFO((order ? std::string {} : order.error()));
    REQUIRE(order.has_value());
    for (auto const& setup: isSparse ? expectations.front().setups : std::span<Setup const> { CompiledOnly })
    {
        auto& machine = machineFor(setup);
        for (auto const position: *order)
        {
            auto const& module = modules[position];
            auto const& expected = expectations[position];
            INFO(setup.name << ": " << module.file);
            machine.reset(expected.interrupts);
            machine.session->setLastExitCode(expected.lastExitCode);
            if (!expected.closeBefore.empty())
            {
                auto const closed = machine.session->close(expected.closeBefore);
                REQUIRE(closed.has_value());
                CHECK(describe(*closed) == expected.closing);
            }
            machine.session->release(expected.released);
            auto const ending = machine.runWithCommands(module);
            INFO((ending ? describe(*ending) : ending.error()));
            CHECK((ending ? std::string {} : ending.error()) == expected.refusal);
            if (!ending)
                continue;
            CHECK(machine.host.output == expected.output);
            CHECK(machine.host.errors == expected.errors);

            auto failure = std::optional<std::string> {};
            if (auto const* const failed = std::get_if<Failure>(&*ending))
                failure = std::format("{} {} {}",
                                      // A command typed at the prompt has no file.
                                      failed->file.empty() ? failed->session : failed->file,
                                      toString(failed->kind),
                                      textOf(failed->range));
            if (auto const* const failed = std::get_if<runtime::RuntimeFailure>(&*ending))
                failure = failed->message;
            CHECK(failure == expected.failure);
            auto abandoned = std::optional<std::string> {};
            if (auto const* const stopped = std::get_if<runtime::Abandoned>(&*ending))
                abandoned = stopped->reason;
            CHECK(abandoned == expected.abandoned);
            auto failed = std::optional<std::string> {};
            if (auto const* const left = std::get_if<runtime::Failed>(&*ending))
                failed = std::format("{} {}", left->code, left->message);
            CHECK(failed == expected.failed);
            CHECK(machine.session->droppedMessage() == expected.dropped);
            if (expected.job)
                machine.surroundings.checkJob(*expected.job);
            CHECK((machine.session->definitions().value_or(std::span<BindingId const> {})
                   | std::views::transform([](BindingId id) { return std::to_underlying(id); })
                   | std::ranges::to<std::vector>())
                  == expected.definitions);
            auto exitCode = std::optional<int> {};
            if (auto const* const exited = std::get_if<runtime::Exited>(&*ending))
                exitCode = exited->code;
            CHECK(exitCode == expected.exitCode);
            auto const isCancelled = std::holds_alternative<runtime::Cancelled>(*ending);
            CHECK(isCancelled == (expected.cancellation == Cancellation::Yes));
            CHECK(std::holds_alternative<Completed>(*ending)
                  == (!expected.failure && !expected.abandoned && !expected.failed && !exitCode
                      && !isCancelled));
            if (expected.questions)
                CHECK(machine.host.questions == *expected.questions);
        }
    }
}

} // namespace

namespace
{
/// The files and folders of the trees, sorted.
std::vector<fs::path> allTrees()
{
    auto paths = std::vector<fs::path> {};
    for (auto const& entry: fs::directory_iterator { fs::path { TreesFolder } })
        paths.push_back(entry.path());
    std::ranges::sort(paths);
    REQUIRE(!paths.empty());
    return paths;
}
} // namespace

TEST_CASE("Trees.files")
{
    for (auto const& path: allTrees())
    {
        // Sections, so that one can be run alone: -c <name>.
        DYNAMIC_SECTION(path.stem().string())
        {
            runTreeFiles(path);
        }
    }
}

TEST_CASE("Trees.checks_for_ctrl_c_everywhere_change_nothing")
{
    for (auto const& path: allTrees())
    {
        DYNAMIC_SECTION(path.stem().string())
        {
            runTreeFiles(path, InterruptChecks::Everywhere);
        }
    }
}

TEST_CASE("Trees.programs_of_the_front_end")
{
    // Written by the checker for the sources beside them.
    auto const fizzbuzz =
        std::string { "1\n2\nFizz\n4\nBuzz\nFizz\n7\n8\nFizz\nBuzz\n11\nFizz\n13\n14\nFizzBuzz\n" };
    for (auto const& [name, output]: { std::pair { "gcd", std::string { "6\n" } },
                                       std::pair { "fizzbuzz", fizzbuzz },
                                       std::pair { "build", std::string {} } })
    {
        INFO(name);
        auto const file =
            readTreeFile(fs::path { ENDO_TREES_OF_THE_FRONT_END } / std::format("{}.tree", name));
        auto const module = compile(file.tree, {});
        REQUIRE(module.has_value());
        for (auto const& setup: Setups)
            machineFor(setup).run(*module, { .output = output });
    }

    // `git add --verbose *.cpp` where there is no such file.
    auto const add = readTreeFile(fs::path { ENDO_TREES_OF_THE_FRONT_END } / "add.tree");
    auto const module = compile(add.tree, {});
    REQUIRE(module.has_value());
    for (auto const& setup: Setups)
    {
        auto& machine = machineFor(setup);
        machine.reset();
        auto const ending = machine.runWithCommands(*module);
        REQUIRE(ending.has_value());
        CHECK(describe(*ending) == "exit 1");
        CHECK(machine.host.errors == "add.endo:2:1: no file matches '*.cpp'\n");
    }
}

namespace
{

/// Adds a statement such as `println (f "argument")` to the end of a file whose first binding is `f`. Its
/// parameter is a `str`, or a list of them.
void printCall(Tree& tree, std::string const& argument)
{
    auto const add = [&](ExprKind kind, TypeId type, std::vector<ExprId> children) {
        return tree.addExpr({ .kind = std::move(kind),
                              .type = type,
                              .range = { .line = 9, .column = 1, .endLine = 9, .endColumn = 2 },
                              .children = std::move(children),
                              .marks = {} });
    };
    auto& types = tree.types();
    auto const str = types.intern(PrimitiveType { Str });
    auto const unit = types.intern(PrimitiveType { Unit });
    auto const signature = std::get<FunctionType>(types[tree.binding(BindingId { 0 }).type]);
    auto const println = BuiltinRef { "println" };
    tree.useFunction({ .target = println,
                       .type = types.intern(
                           FunctionType { .parameter = types.intern(TypeVariable { 0 }), .result = unit }),
                       .arity = 1,
                       .generics = { {} },
                       .marks = {} });
    auto value = add(StringExpr { argument }, str, {});
    if (signature.parameter != str)
        value = add(ListExpr {}, signature.parameter, { value });
    auto const call = add(CallDirectExpr { .target = TopLevelRef { BindingId { 0 } }, .typeArguments = {} },
                          signature.result,
                          { value });
    auto const printed =
        add(CallDirectExpr { .target = println, .typeArguments = { signature.result } }, unit, { call });
    tree.setMain({ .statements = { printed }, .notChecked = {}, .cleanup = {} });
}

} // namespace

TEST_CASE("Trees.functions_of_the_front_end_that_run_commands")
{
    struct Row
    {
        std::string file;
        bool isFunction = false; ///< Whether the file only defines a function, which is then called.
        std::string output;
        std::string errors;
        std::string ending;
    };

    auto const setup = GENERATE(from_range(Setups));
    auto& machine = machineFor(setup);
    for (auto const& [name, isFunction, output, errors, ending]: {
             Row { .file = "upper",
                   .isFunction = true,
                   .output = "A\nB\nOk ()\n",
                   .errors = "",
                   .ending = "completed" },
             // There is no git here, so these two show how far they get without a repository.
             Row { .file = "recent",
                   .isFunction = true,
                   .output = "Error { code = 127; message = \"'git' was not found\" }\n",
                   .errors = "",
                   .ending = "completed" },
             Row { .file = "version",
                   .output = "",
                   .errors = "version.endo:2:22: 'git' was not found\n",
                   .ending = "exit 127" },
         })
    {
        INFO(setup.name << ": " << name);
        machine.reset();
        auto const argument = machine.surroundings.write("names", "b\na\n");
        auto tree =
            readTreeFile(fs::path { ENDO_TREES_OF_THE_FRONT_END } / std::format("{}.tree", name)).tree;
        if (isFunction)
            printCall(tree, argument);
        auto const module = compile(tree, {});
        INFO((module ? std::string {} : module.error().message));
        REQUIRE(module.has_value());
        auto const ended = machine.runWithCommands(*module);
        REQUIRE(ended.has_value());
        CHECK(describe(*ended) == ending);
        CHECK(machine.host.output == output);
        CHECK(machine.host.errors == errors);
    }
}

TEST_CASE("Trees.a_computed_argument_of_a_built_in_command_is_no_option")
{
    auto const setup = GENERATE(from_range(Setups));
    INFO(setup.name);
    auto program = Program {};
    program.tree.useCommand("echo");
    auto const ran = program.result(program.unit, program.error());
    auto const marked = [&](std::string const& name, TypeId type) {
        return program.use(name, program.fun({ type }, type), 1, {});
    };
    auto const data = [&](std::string const& text) {
        return program.callOf(marked("Command.data", program.str), program.str, { program.text(text) });
    };
    auto const dataWords = [&](std::vector<std::string> const& texts) {
        auto const list = program.list(program.str);
        auto words = std::vector<ExprId> {};
        for (auto const& text: texts)
            words.push_back(program.text(text));
        return program.callOf(
            marked("Command.dataWords", list), list, { program.node(ListExpr {}, list, std::move(words)) });
    };
    auto const echo = [&](std::vector<ExprId> const& arguments) {
        auto stage = CommandStage {
            .runs = BuiltinCommand { "echo" }, .range = Program::Range, .arguments = {}, .redirects = {}
        };
        for (auto const argument: arguments)
            stage.arguments.push_back({ .value = argument, .pattern = {} });
        return program.node(
            CommandExpr { .mode = CommandMode::Print, .variables = {}, .input = {}, .stages = { stage } },
            ran);
    };
    // As a written word, `-n` would take the line break away.
    program.statements = { program.block({ program.let(0, echo({ data("-n"), program.text("x") })),
                                           program.let(1, echo({ dataWords({ "-n", "y" }) })),
                                           program.let(2, echo({ program.text("-n"), data("z") })),
                                           program.node(UnitExpr {}, program.unit) }) };
    auto const module = compiled(program);
    auto& machine = machineFor(setup);
    machine.reset();
    auto const ended = machine.runWithCommands(module);
    REQUIRE(ended.has_value());
    CHECK(describe(*ended) == "completed");
    CHECK(machine.host.output == "-n x\n-n y\nz");
}

namespace
{

/// How a test calls a kept function.
constexpr auto Name = "tool";

/// Runs a program that keeps a function to complete arguments.
/// @param build Builds the statements in front of its result, which has the text of the argument.
void keepFunction(runtime::Session& session, std::function<std::vector<ExprId>(Program&)> const& build)
{
    auto program = Program {};
    auto const& str = program.str;
    auto const completion = program.builtinRecord("Completion",
                                                  { { .name = "text", .type = str },
                                                    { .name = "description", .type = str },
                                                    { .name = "detail", .type = str } });
    auto const completions = program.list(completion);
    auto const entry = program.builtin("Completion.entry", program.fun({ str }, completion), 1);
    auto const parameters = std::vector { program.list(str), str };
    auto const keep = program.builtin(
        "Completion.register", program.fun({ str, program.fun(parameters, completions) }, program.unit), 2);
    auto body = build(program);
    body.push_back(program.node(
        ListExpr {}, completions, { program.callOf(entry, completion, { program.local(1, str) }) }));
    auto const function = program.lambda({ Program::param(0, parameters[0]), Program::param(1, str) },
                                         program.block(std::move(body)));
    program.statements.push_back(program.callOf(keep, program.unit, { program.text(Name), function }));
    auto const ending = session.run(compiled(program));
    INFO((ending ? describe(*ending) : ending.error()));
    REQUIRE(ending.has_value());
    REQUIRE(std::holds_alternative<Completed>(*ending));
}

/// Calls the function that keepFunction() has kept.
auto callFunction(runtime::Session& session, std::chrono::milliseconds limit)
{
    auto const* const function = session.completer(Name);
    REQUIRE(function != nullptr);
    auto result = session.call<std::vector<runtime::natives::Completion>>(
        *function, limit, std::vector<std::string> { "first" }, std::string { "text" });
    INFO((result ? std::string {} : result.error()));
    REQUIRE(result.has_value());
    return *std::move(result);
}

/// A loop without an end.
ExprId endlessLoop(Program& program)
{
    return program.node(WhileExpr {}, program.unit, { program.flag(), program.nothing() });
}

/// Runs `endo-test-program` with arguments, and drops the result.
ExprId runProgram(Program& program, std::vector<std::string> const& arguments)
{
    auto stage = CommandStage { .runs = ExternalProgram { program.text("endo-test-program") },
                                .range = Program::Range,
                                .arguments = {},
                                .redirects = {} };
    for (auto const& argument: arguments)
        stage.arguments.push_back({ .value = program.text(argument), .pattern = {} });
    auto const command = program.node(
        CommandExpr { .mode = CommandMode::Print, .variables = {}, .input = {}, .stages = { stage } },
        program.result(program.unit, program.error()));
    return program.let(2, command);
}

/// Runs `endo-test-program` with `exec` and binds the result to a local.
ExprId execProgram(Program& program, uint32_t local, TypeId error, std::vector<std::string> const& arguments)
{
    auto const texts = program.list(program.str);
    auto const result = program.result(program.unit, error);
    auto elements = std::vector<ExprId> {};
    for (auto const& argument: arguments)
        elements.push_back(program.text(argument));
    auto const exec = program.use("exec", program.fun({ program.str, texts }, result), 2, {});
    return program.let(
        local,
        program.callOf(
            exec, result, { program.text(ENDO_TEST_PROGRAM), program.node(ListExpr {}, texts, elements) }));
}

} // namespace

TEST_CASE("Trees.kept_functions")
{
    struct Row
    {
        std::string name;
        std::function<std::vector<ExprId>(Program&)> build;
        std::string ending;
        std::string errors;
        std::vector<runtime::CtrlC> interrupts;
        std::chrono::milliseconds limit { 10'000 };
        fs::path start; ///< The limit begins once this file is there; empty for at once.
    };

    using enum runtime::CtrlC;
    constexpr auto Short = std::chrono::milliseconds { 100 };
    auto const setup = GENERATE(from_range(Setups));
    auto& machine = machineFor(setup);
    auto const secondRuns = machine.surroundings.pathOf("secondRuns");
    for (auto const& [name, build, expected, errors, interrupts, limit, limitStart]: {
             Row { .name = "prints, also by a command",
                   .build =
                       [](Program& p) {
                           return std::vector { p.println(p.text("printed")), runProgram(p, { "both" }) };
                       },
                   .ending = "completed",
                   .errors = "errors\n",
                   .interrupts = {} },
             Row { .name = "fails",
                   .build =
                       [](Program& p) {
                           return std::vector { p.println(
                               p.arith(ArithOp::Div, p.integer(), p.integer("0"))) };
                       },
                   .ending = "failure of divisionByZero in test.endo, line 1",
                   .errors = {},
                   .interrupts = {} },
             Row { .name = "loops",
                   .build = [](Program& p) { return std::vector { endlessLoop(p) }; },
                   .ending = "limit reached",
                   .errors = {},
                   .interrupts = {},
                   .limit = Short },
             Row { .name = "loops in its cleanup too",
                   .build =
                       [](Program& p) {
                           return std::vector { p.node(
                               TryFinallyExpr {}, p.unit, { endlessLoop(p), endlessLoop(p) }) };
                       },
                   .ending = "limit reached",
                   .errors = {},
                   .interrupts = {},
                   .limit = Short },
             Row { .name = "runs a program for long",
                   .build = [](Program& p) { return std::vector { runProgram(p, { "wait", "30000" }) }; },
                   .ending = "limit reached",
                   .errors = {},
                   .interrupts = {},
                   .limit = Short },
             Row { .name = "exec",
                   .build =
                       [&](Program& p) {
                           auto const error = p.error();
                           auto const file = commands::fromSystemPath(secondRuns);
                           return std::vector { execProgram(p, 2, error, { "both" }),
                                                execProgram(p, 3, error, { "wait", "30000", file }) };
                       },
                   .ending = "limit reached",
                   .errors = "errors\n",
                   .interrupts = {},
                   .limit = Short,
                   // On a busy computer, the first program alone can take longer than any limit.
                   .start = secondRuns },
             Row { .name = "Ctrl-C in a loop",
                   .build = [](Program& p) { return std::vector { endlessLoop(p) }; },
                   .ending = "cancelled",
                   .errors = {},
                   .interrupts = { NotPressed, Pressed } },
             Row { .name = "Ctrl-C while a program runs",
                   .build = [](Program& p) { return std::vector { runProgram(p, { "wait", "30000" }) }; },
                   .ending = "cancelled",
                   .errors = {},
                   .interrupts = { NotPressed, NotPressed, NotPressed, NotPressed, NotPressed, Pressed } },
         })
    {
        INFO(setup.name << ": " << name);
        machine.reset();
        machine.system.files.addExecutable(ENDO_TEST_PROGRAM);
        keepFunction(*machine.session, build);
        machine.host.reset(interrupts);
        machine.clock.holdUntil(limitStart);
        auto const start = std::chrono::steady_clock::now();
        auto const result = callFunction(*machine.session, limit);
        machine.clock.holdUntil({});
        CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds { 25 });
        CHECK(describe(result.ending) == expected);
        CHECK(result.errors == errors);
        CHECK(result.value.has_value() == (expected == "completed"));
        if (result.value)
            CHECK(result.value->front().text == "text");
        CHECK(machine.host.output.empty());
        CHECK(machine.host.errors.empty());
        CHECK(machine.surroundings.takeOutput().empty());
        CHECK(machine.surroundings.takeErrors().empty());
    }
}

TEST_CASE("Trees.a_kept_function_called_often_leaves_nothing_behind")
{
    // There is less room than one module, one handle or the smallest object for each call would need.
    auto host = TestHost {};
    auto system = runtime::testing::TestLibrary {};
    auto limits = runtime::defaultLimits();
    limits.maxInstances = 2;
    limits.maxHostRoots = 1'000;
    limits.maxGcHeapBytes = 200'000;
    auto session = runtime::Session::create({ .limits = limits, .library = &system.library }, host);
    INFO((session ? std::string {} : session.error()));
    REQUIRE(session.has_value());
    keepFunction(*session, [](Program&) { return std::vector<ExprId> {}; });
    auto const* const function = session->completer(Name);
    REQUIRE(function != nullptr);
    auto const arguments = std::vector<std::string> {};
    auto failed = 0;
    for ([[maybe_unused]] auto const call: std::views::iota(0, 20'000))
        if (auto const result = session->call<std::vector<runtime::natives::Completion>>(
                *function, std::chrono::seconds { 10 }, arguments, std::string {});
            !result || !result->value)
            ++failed;
    CHECK(failed == 0);
}

TEST_CASE("Trees.values_are_shown_as_text_without_a_display")
{
    auto host = TestHost {};
    auto options = runtime::SessionOptions {};
    options.engine = GENERATE(runtime::EngineKind::Compiled, runtime::EngineKind::Interpreter);
    auto session = runtime::Session::create(options, host);
    REQUIRE(session.has_value());
    auto const file = readTreeFile(fs::path { TreesFolder } / "values-shown-by-the-prompt.tree");
    auto const ending = session->run(compile(file.tree, {}).value());
    REQUIRE(ending.has_value());
    CHECK(describe(*ending) == "completed");
    CHECK(host.output
          == "\"a\\\"b\"\n5\nrun\n<function>\n[1; 2]\n"
             "[{ name = \"x y\"; ratio = 0.25; good = true; tags = [1]; other = 7 }; "
             "{ name = \"\"; ratio = 1000000.0; good = false; tags = []; other = 8 }]\n"
             "[]\n[(1, \"one\")]\n# Title\n[Some 1]\n");
}

TEST_CASE("Trees.the_shell_calls_the_functions_it_was_given")
{
    // With garbage collected at every call, so that only what is kept is there later.
    auto const& setup = GENERATE(from_range(Setups));
    auto host = TestHost {};
    auto options = runtime::SessionOptions {};
    options.engine = setup.engine;
    options.collectGarbage = setup.collectGarbage;
    auto session = runtime::Session::create(options, host);
    REQUIRE(session.has_value());
    auto const run = [&](std::string_view name) {
        auto const file = readTreeFile(fs::path { TreesFolder } / "functions-given-to-the-shell"
                                       / std::format("{}.tree", name));
        auto const ending = session->run(compile(file.tree, {}).value());
        REQUIRE(ending.has_value());
        CHECK(describe(*ending) == "completed");
    };
    auto const call = [&](std::string_view name) {
        auto const& functions = session->shellFunctions();
        auto const found = functions.find(name);
        REQUIRE(found != functions.end());
        auto const called = session->call<std::string>(*found->second, std::chrono::seconds { 10 });
        REQUIRE(called.has_value());
        return called->value.value_or("nothing");
    };
    run("first");
    CHECK(call("Prompt.indicator") == "> ");
    CHECK(call("Prompt.colorPath") == "red");
    // As for a directory config, after which the ones from before come back.
    auto const before = session->shellFunctions();
    run("second");
    CHECK(call("Prompt.indicator") == "$ ");
    CHECK(call("Prompt.colorPath") == "red");
    session->setShellFunctions(before);
    CHECK(call("Prompt.indicator") == "> ");
}

TEST_CASE("Trees.a_function_of_the_shell_looks_at_the_prompt_but_does_not_change_it")
{
    auto machine = Machine { Setups[1] };
    for (auto const* const name: { "command-in-the-background", "commands-in-functions-given-to-the-shell" })
    {
        auto const file = readTreeFile(fs::path { TreesFolder } / std::format("{}.tree", name));
        auto const ending = machine.session->run(compile(file.tree, {}).value());
        REQUIRE(ending.has_value());
        REQUIRE(describe(*ending) == "completed");
    }
    auto const call = [&](std::string_view name) {
        auto const function = machine.session->shellFunctions().find(name)->second;
        auto const called = machine.session->call<std::string>(*function, std::chrono::seconds { 10 });
        REQUIRE(called.has_value());
        return called->value.value_or("nothing");
    };
    auto const home = machine.surroundings.home();
    CHECK_THAT(call("jobs"), StartsWith("[1]+ ") && ContainsSubstring("endo-test-program wait 300"));
    CHECK(call("source") == "source: only the prompt has this command");
    CHECK(call("unset") == "unset: only the prompt has this command");
    CHECK(call("set-user-var") == "set-user-var: only the prompt has this command");
    CHECK(call("wait") == "wait: there is no job control here");
    CHECK(machine.surroundings.shell.requests == 0);
    CHECK(machine.surroundings.home() == home);
    machine.surroundings.finishJobs();
}

TEST_CASE("Trees.values_of_prompt_commands_do_not_pile_up")
{
    // Each command makes a string that takes a good part of the heap.
    constexpr auto Commands = uint32_t { 40 };
    constexpr auto Length = std::string_view { "1000000" };

    struct Row
    {
        bool isKept;
        bool isReleased;
        std::string_view ending;
    };

    auto const [isKept, isReleased, ending] = GENERATE(Row { false, false, "completed" },
                                                       Row { true, true, "completed" },
                                                       Row { true, false, "out of memory" });
    INFO(isKept << isReleased);
    auto host = TestHost {};
    auto options = runtime::SessionOptions {};
    options.engine = runtime::EngineKind::Interpreter;
    options.limits.maxGcHeapBytes = uint64_t { 1 } << 24U;
    auto session = runtime::Session::create(options, host);
    REQUIRE(session.has_value());
    auto last = std::string { "completed" };
    for (auto const number: std::views::iota(uint32_t { 0 }, Commands))
    {
        auto const name = std::format("session:{}", number);
        auto program = Program { FileKind::Session, "", name };
        auto const text = program.tree.addBinding({ .name = "text",
                                                    .type = program.str,
                                                    .generics = {},
                                                    .outlivesCommand = isKept,
                                                    .definition = Value {} });
        auto const repeat =
            program.use("repeat", program.fun({ program.i64, program.str }, program.str), 2, {});
        program.statements.push_back(program.node(
            InitTopLevelExpr { text },
            program.unit,
            { program.callOf(
                repeat, program.str, { program.literal(I64, std::string { Length }), program.text("x") }) }));
        auto const ended = session->run(compiled(program));
        REQUIRE(ended.has_value());
        last = describe(*ended);
        if (last != "completed")
            break;
        if (isReleased)
            session->release(std::array { runtime::DefinitionName { .session = name, .name = "text" } });
    }
    CHECK(last == ending);
}

TEST_CASE("Trees.what_a_session_tells_of_the_command_before")
{
    auto host = TestHost {};
    auto options = runtime::SessionOptions {};
    options.engine = runtime::EngineKind::Interpreter;
    auto session = runtime::Session::create(options, host);
    REQUIRE(session.has_value());
    auto const module =
        compile(readTreeFile(fs::path { TreesFolder } / "prompt-command-left-with-a-failure-in-cleanup.tree")
                    .tree,
                {})
            .value();
    REQUIRE(session->run(module).has_value());
    CHECK(session->droppedMessage() == "no luck");
    CHECK(session->definitions().has_value());

    // A command that is refused. The message has no file, as the command was typed.
    auto const refused = session->run(module);
    REQUIRE(!refused.has_value());
    CHECK(refused.error() == "there is a module 'session:left-stuck' already");
    CHECK(session->droppedMessage().empty());
    CHECK(!session->definitions().has_value());

    // Closing where nothing is open.
    auto again = CompiledModule { module };
    again.name = "session:left-again";
    REQUIRE(session->run(again).has_value());
    CHECK(session->droppedMessage() == "no luck");
    CHECK(session->close("session:none") == runtime::Ending { Completed {} });
    CHECK(session->droppedMessage().empty());
}

TEST_CASE("Trees.initialisation_order")
{
    auto const module = [](std::string const& name, std::vector<std::string> imports) {
        return CompiledModule { .name = name, .file = name + ".endo", .imports = std::move(imports) };
    };
    auto const names = [](std::vector<CompiledModule> const& modules) {
        auto const order = runtime::initialisationOrder(modules);
        if (!order)
            return order.error();
        auto result = std::string {};
        for (auto const position: *order)
            result += modules[position].name;
        return result;
    };
    // D is imported twice. B stands before C in A's import lines, whatever the order of the files is.
    CHECK(names({ module("A", { "B", "C" }), module("C", { "D" }), module("D", {}), module("B", { "D" }) })
          == "DBCA");
    // Nor if nothing but the import lines of A says it.
    CHECK(names({ module("C", {}), module("B", {}), module("A", { "B", "C" }) }) == "BCA");
    CHECK(names({ module("A", { "B" }) }) == "the module 'B' is missing, which 'A.endo' imports");
    CHECK(names({ module("A", { "B" }), module("B", { "A" }) })
          == "the module 'A' imports itself, through 'B.endo'");
    // Two scripts have the same name, none.
    auto other = module("A", {});
    other.file = "other/A.endo";
    CHECK(names({ module("", {}), module("", {}), module("A", {}), other })
          == "there are two modules named 'A': 'A.endo' and 'other/A.endo'");

    // A command typed at the prompt has no file that a message could name.
    auto typed = module("session:1", { "X" });
    typed.file.clear();
    CHECK(names({ typed }) == "the module 'X' is missing, which the command imports");

    // What the session has already is left out, given or not.
    auto const later = std::array { module("C", { "D" }), module("A", { "B", "C" }) };
    auto const order = runtime::initialisationOrder(
        later, [](std::string_view name) { return name == "B" || name == "C" || name == "D"; });
    CHECK(order == std::vector<std::size_t> { 1 });
}

TEST_CASE("Trees.a_hundred_modules")
{
    // Each has a value one larger than that of the module before it.
    constexpr auto Count = 100;
    auto modules = std::vector<CompiledModule> {};
    for (auto const number: std::views::iota(0, Count))
    {
        auto program = Program { FileKind::Module, std::format("Hundred{}.endo", number) };
        auto const value = program.value("value", program.i64);
        auto initial = program.literal(I64, "0");
        if (number > 0)
        {
            auto const before = std::format("Hundred{}", number - 1);
            auto const import = ImportRef { .module = before, .name = "value" };
            program.tree.useModule(before);
            program.tree.useFunction(
                { .target = import, .type = program.i64, .arity = 0, .generics = {}, .marks = {} });
            initial =
                program.arith(Add,
                              program.node(ImportExpr { .target = import, .typeArguments = {} }, program.i64),
                              program.literal(I64, "1"));
        }
        program.statements.push_back(program.init(value, initial));
        if (number == Count - 1)
            program.print(program.topLevel(value, program.i64));
        modules.push_back(compiled(program));
    }
    for (auto const& setup: Setups)
    {
        INFO(setup.name);
        for (auto const& module: modules)
            machineFor(setup).run(module, { .output = &module == &modules.back() ? "99\n" : "" });
    }
}

TEST_CASE("Trees.places_in_sequences")
{
    // A node with a yield is cut into pieces, which still have its range.
    auto const file = readTreeFile(fs::path { TreesFolder } / "sequence-with-yield-all-before-more.tree");
    auto const module = compile(file.tree, {});
    REQUIRE(module.has_value());
    auto places = 0;
    for (auto const index: std::views::iota(uint32_t { 0 }))
    {
        auto const id = ExprId { index };
        if (!file.tree.contains(id))
            break;
        auto const& expr = file.tree.expr(id);
        auto const isYield =
            std::holds_alternative<YieldExpr>(expr.kind) || std::holds_alternative<YieldAllExpr>(expr.kind);
        if (!isYield && !std::holds_alternative<ForRangeExpr>(expr.kind))
            continue;
        INFO(textOf(expr.range));
        CHECK(std::ranges::contains(module->positions, expr.range, &SourcePosition::range));
        ++places;
    }
    CHECK(places == 8);
}

TEST_CASE("Trees.what_the_session_needs_to_know")
{
    auto const at = [](uint32_t line, uint32_t column, uint32_t endColumn) {
        return SourceRange { .line = line, .column = column, .endLine = line, .endColumn = endColumn };
    };
    auto const inc = readTreeFile(fs::path { TreesFolder } / "inc.tree");
    auto const compilation = compile(inc.tree, {});
    REQUIRE(compilation.has_value());
    auto const& module = *compilation;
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
    for (auto const& [function, instruction, range, role]: module.positions)
    {
        auto const& code = decoded->code.at(function - imported).body.at(instruction);
        INFO(function << ":" << instruction << " " << wasm::opcodeInfo(code.opcode).text);
        CHECK(range.line == function - imported + 1);
        if (code.opcode == wasm::Opcode::I64Add || code.opcode == wasm::Opcode::Throw)
            CHECK(range == at(1, 13, 18));
        if (code.opcode == wasm::Opcode::I64Add)
            CHECK(role == InstructionRole::Work);
        if (code.opcode == wasm::Opcode::End)
            CHECK(role == InstructionRole::Added);
        if (code.opcode == wasm::Opcode::I64Const && function == imported + 1)
            CHECK(role == InstructionRole::Operand);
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
            { type, Sub, "inf", "inf", NotANumber },
            { type, Mul, "-1.0", "0.0", "-0.0" },
            { type, Div, "1.0", "0.0", "inf" },
            { type, Div, "-1.0", "0.0", "-inf" },
            { type, Div, "0.0", "0.0", NotANumber },
            { type, Div, "1.0", "2.0", "0.5" },
            { type, Mod, "5.5", "2.0", "1.5" },
            { type, Mod, "-5.5", "2.0", "-1.5" },
            { type, Mod, "5.5", "-2.0", "1.5" },
            { type, Mod, "-4.0", "2.0", "-0.0" },
            { type, Mod, "1.0", "0.0", NotANumber },
            { type, Mod, "1.0", "inf", "1.0" },
            { type, Mod, "inf", "1.0", NotANumber },
            { type, Pow, "2.0", "-1.0", "0.5" },
            { type, Pow, "nan", "0.0", "1.0" },
            { type, Pow, "-1.0", "0.5", NotANumber },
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

// ---- Comparison

namespace
{

// What addComparison() prints with the operators in the order of CompareOp, if the first value is less than
// the second, equal to it, greater, or none of them, as with nan.
constexpr auto Less = std::string_view { "false true true true false false " };
constexpr auto Equal = std::string_view { "true false false true false true " };
constexpr auto Greater = std::string_view { "false true false false true true " };
constexpr auto Unordered = std::string_view { "false true false false false false " };

/// Adds a function that takes two values and prints what each operator says of them, with a space after
/// each. One function for many values, as Isoline's time to compile grows with the code.
/// @param program The program.
/// @param type The type of the values.
/// @param ops The operators.
/// @return The function.
BindingId addComparison(Program& program, TypeId type, std::span<CompareOp const> ops)
{
    auto const str = program.str;
    auto const concat = program.use("concat", program.fun({ str, str }, str), 2, {});
    auto results = program.literal(Str, "");
    for (auto const op: ops)
    {
        auto const result =
            program.toText(program.compare(op, program.local(0, type), program.local(1, type)));
        auto const line = program.callOf(concat, str, { result, program.literal(Str, " ") });
        results = program.callOf(concat, str, { results, line });
    }
    return program.function(
        "compare", { Program::param(0, type), Program::param(1, type) }, program.printlnAtEnd(results));
}

/// Compares many pairs of values in one program.
class Comparisons
{
  public:
    /// Adds a pair.
    /// @param type The type of the values.
    /// @param left The first value.
    /// @param right The second value.
    /// @param results What the operators say of them.
    void add(Primitive type, std::string const& left, std::string const& right, std::string_view results)
    {
        _rows.push_back({ .name = std::format("{} {} and {}", primitiveInfo(type).name, left, right),
                          .build =
                              [this, type, left, right](Program& p) {
                                  auto const arguments =
                                      std::vector { p.literal(type, left), p.literal(type, right) };
                                  return p.callOf(TopLevelRef { functionFor(p, type) }, p.unit, arguments);
                              },
                          .text = std::string { results } });
    }

    /// Runs them all, once.
    void run() const { runPrinting(_rows); }

  private:
    /// The function that compares values of @p type, made when it is first needed.
    BindingId functionFor(Program& program, Primitive type)
    {
        constexpr auto Ops = std::array { Eq, Ne, Lt, Le, Gt, Ge };
        auto const isOrdered = type != Bool && type != Unit;
        auto const allowed = std::span<CompareOp const> { Ops }.first(isOrdered ? Ops.size() : 2);
        if (!_functions.contains(type))
            _functions.emplace(type, addComparison(program, program.primitive(type), allowed));
        return _functions.at(type);
    }

    std::vector<Printed> _rows;
    std::map<Primitive, BindingId> _functions;
};

} // namespace

TEST_CASE("Trees.compare")
{
    auto comparisons = Comparisons {};
    auto const addPair = [&](Primitive type, std::string const& less, std::string const& more) {
        comparisons.add(type, less, less, Equal);
        comparisons.add(type, more, more, Equal);
        comparisons.add(type, less, more, Less);
        comparisons.add(type, more, less, Greater);
    };
    for (auto const& [type, least, most]: wholeTypes())
        addPair(type, least, most);
    for (auto const type: { I8, I16, I32, I64 })
        addPair(type, "-1", "0");
    for (auto const type: { F32, F64 })
    {
        addPair(type, "-inf", "inf");
        addPair(type, "1.0", "1.5");
        comparisons.add(type, "0.0", "-0.0", Equal);
        comparisons.add(type, "-0.0", "0.0", Equal);
        comparisons.add(type, "nan", "nan", Unordered);
        comparisons.add(type, "1.0", "nan", Unordered);
    }
    for (auto const* const left: { "false", "true" })
        for (auto const* const right: { "false", "true" })
            comparisons.add(
                Bool, left, right, std::string_view { left } == right ? "true false " : "false true ");
    comparisons.add(Unit, "()", "()", "true false ");
    comparisons.run();
}

TEST_CASE("Trees.compare_strings")
{
    // Every string is less than those after it. In UTF-16, 😀 would come before U+FFFF.
    constexpr auto Ascending =
        std::to_array<std::string_view>({ "", "a", "ab", "b", "ba", "z", "ü", "€", "\uFFFF", "😀", "😀a" });
    auto comparisons = Comparisons {};
    for (auto const text: Ascending)
        comparisons.add(Str, std::string { text }, std::string { text }, Equal);
    for (auto const& [less, greater]: std::views::pairwise(Ascending))
    {
        comparisons.add(Str, std::string { less }, std::string { greater }, Less);
        comparisons.add(Str, std::string { greater }, std::string { less }, Greater);
    }
    comparisons.run();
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
        { F32, "2147483648", I32, std::nullopt },
        { F32, "2147483520", I32, "2147483520" },
        { F32, "9223372036854775808", I64, std::nullopt },
        { F32, "9223371487098961920", I64, "9223371487098961920" },
        { F32, "-9223372036854775808", I64, "-9223372036854775808" },
        { F32, "18446744073709551616", U64, std::nullopt },
        { F32, "18446742974197923840", U64, "18446742974197923840" },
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
        { U64, "9223372586610589697", F32, "9.223373e18" },
        { F64, "0.1", F32, "0.1" },
        { F32, "0.1", F64, "0.10000000149011612" },
        { F64, "1e300", F32, "inf" },
        { F64, "nan", F32, "nan" },
        { F32, "-0.0", F64, "-0.0" },
    });
    auto values = std::vector<Printed> {};
    auto failures = std::vector<TreeCase> {};
    // One function for each pair of types converts and prints all values, as Isoline's time to compile grows
    // with the code.
    auto converters = std::map<std::pair<Primitive, Primitive>, BindingId> {};
    for (auto const& row: rows)
    {
        auto const name =
            std::format("{} {} to {}", primitiveInfo(row.from).name, row.value, primitiveInfo(row.to).name);
        auto const build = [row, &converters](Program& p) {
            auto const from = p.primitive(row.from);
            auto const types = std::pair { row.from, row.to };
            if (!converters.contains(types))
                converters.emplace(types,
                                   p.function("convert",
                                              { Program::param(0, from) },
                                              p.printlnAtEnd(p.convert(row.to, p.local(0, from)))));
            return p.callOf(TopLevelRef { converters.at(types) }, p.unit, { p.literal(row.from, row.value) });
        };
        if (row.text)
            values.push_back({ .name = name, .build = build, .text = *row.text });
        else
            failures.push_back({ .name = name, .build = [row](Program& p) {
                                    auto const value = p.convert(row.to, p.literal(row.from, row.value));
                                    p.print(value);
                                    return Expected { .output = "", .ending = p.failureAt(value, Narrowing) };
                                } });
    }
    runPrinting(values);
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

TEST_CASE("Trees.shifts_are_compiled_in_place")
{
    auto const name = GENERATE(as<std::string> {}, "shiftLeft", "shiftRight");
    auto const type = GENERATE(I8, I16, I32, I64, U8, U16, U32, U64);
    INFO(name << " " << primitiveInfo(type).name);
    auto program = Program {};
    auto const id = program.primitive(type);
    auto const shift = program.use(name,
                                   program.fun({ program.variable(0), program.i64 }, program.variable(0)),
                                   2,
                                   { {} },
                                   { ShiftAmount });
    // The body, so a tail call: it returns all the same.
    auto const value = program.node(
        CallDirectExpr { .target = shift, .typeArguments = { id }, .position = CallPosition::Tail },
        id,
        { program.node(LocalExpr { LocalId { 0 } }, id), program.literal(I64, "1") });
    program.function("f", { Program::param(0, id) }, value);
    program.main({});
    CHECK_THAT(program.messages(), IsEmpty());
    auto const module = compile(program.tree, {});
    REQUIRE(module.has_value());
    auto const decoded = wasm::decodeModule(module->bytes, isoline::FeatureSet::wasm3());
    REQUIRE(decoded.has_value());
    // Neither a box nor a call.
    CHECK(std::ranges::none_of(decoded->code.at(0).body, [](wasm::Instruction const& instruction) {
        return instruction.opcode == wasm::Opcode::StructNew || instruction.opcode == wasm::Opcode::Call;
    }));
    CHECK(decoded->importedCount(wasm::ExternKind::Func) == 0);
}

// ---- Loops

TEST_CASE("Trees.forRange")
{
    struct Range
    {
        Primitive type;
        std::string start;
        std::string step;
        std::string end;
        std::vector<std::string> numbers; ///< What it counts.

        Range(Primitive itsType,
              std::string itsStart,
              std::string itsStep,
              std::string itsEnd,
              std::vector<std::string> itsNumbers):
            type { itsType },
            start { std::move(itsStart) },
            step { std::move(itsStep) },
            end { std::move(itsEnd) },
            numbers { std::move(itsNumbers) }
        {
        }
    };

    auto ranges = std::vector<Range> {
        { I64, "1", "1", "3", { "1", "2", "3" } },
        { I64, "3", "1", "1", {} },
        { I64, "3", "-1", "1", { "3", "2", "1" } },
        { I64, "1", "-1", "3", {} },
        { I64, "1", "4", "10", { "1", "5", "9" } },
        { I64, "10", "-4", "1", { "10", "6", "2" } },
        { I64, "1", "100", "3", { "1" } },
        { I64, "-1", "1", "1", { "-1", "0", "1" } },
        { I64,
          "-9223372036854775808",
          "9223372036854775807",
          "9223372036854775807",
          { "-9223372036854775808", "-1", "9223372036854775806" } },
        { I64,
          "9223372036854775807",
          "-9223372036854775808",
          "-9223372036854775808",
          { "9223372036854775807", "-1" } },
        { I8, "-128", "127", "127", { "-128", "-1", "126" } },
        { I8, "127", "-128", "-128", { "127", "-1" } },
        { I8, "126", "3", "127", { "126" } },
        { I32, "2147483647", "-2147483648", "-2147483648", { "2147483647", "-1" } },
        { U8, "0", "100", "255", { "0", "100", "200" } },
        { U8, "127", "1", "129", { "127", "128", "129" } },
        { U32, "2147483647", "1", "2147483649", { "2147483647", "2147483648", "2147483649" } },
        { U64, "0", "9223372036854775808", "18446744073709551615", { "0", "9223372036854775808" } },
    };
    // Up to the largest value and down to the smallest, over the whole type, and not at all.
    for (auto const& [type, least, most]: wholeTypes())
    {
        ranges.emplace_back(type, most, "1", most, std::vector<std::string> { most });
        ranges.emplace_back(type, least, "1", least, std::vector<std::string> { least });
        ranges.emplace_back(type, most, "0", most, std::vector<std::string> {});
        ranges.emplace_back(type, least, "0", most, std::vector<std::string> {});
        ranges.emplace_back(type, most, "1", least, std::vector<std::string> {});
        ranges.emplace_back(type, most, most, most, std::vector<std::string> { most });
        if (primitiveInfo(type).numberClass == NumberClass::Signed)
        {
            ranges.emplace_back(type, least, "-1", least, std::vector<std::string> { least });
            ranges.emplace_back(type, least, "-1", most, std::vector<std::string> {});
            ranges.emplace_back(type, "0", least, least, std::vector<std::string> { "0", least });
        }
        else
        {
            ranges.emplace_back(type, "0", most, most, std::vector<std::string> { "0", most });
        }
    }

    // One function for each type counts them all, as Isoline's time to compile grows with the code.
    auto program = Program {};
    auto& p = program;
    auto counters = std::map<Primitive, BindingId> {};
    for (auto const& limits: wholeTypes())
    {
        auto const type = p.primitive(limits.type);
        auto const param = [&](uint32_t number) {
            return p.node(LocalExpr { LocalId { number } }, type);
        };
        auto const loop =
            p.node(ForRangeExpr { .local = LocalId { 3 }, .name = "n" },
                   p.unit,
                   { param(0), param(1), param(2), p.println(p.node(LocalExpr { LocalId { 3 } }, type)) });
        counters.emplace(
            limits.type,
            p.function("count",
                       { Program::param(0, type), Program::param(1, type), Program::param(2, type) },
                       loop));
    }
    auto expected = Expected {};
    for (auto const& [type, start, step, end, numbers]: ranges)
    {
        // Says which range it is, so that a wrong output shows where it went wrong.
        auto const title = std::format("{} {}..{}..{}", primitiveInfo(type).name, start, step, end);
        p.print(p.literal(Str, title));
        p.statements.push_back(
            p.callOf(TopLevelRef { counters.at(type) },
                     p.unit,
                     { p.literal(type, start), p.literal(type, step), p.literal(type, end) }));
        expected.output += title + "\n";
        for (auto const& counted: numbers)
            expected.output += counted + "\n";
    }
    auto const module = compiled(program);
    for (auto const& setup: Setups)
    {
        INFO(setup.name);
        machineFor(setup).run(module, expected);
    }
}

TEST_CASE("Trees.loops_hand_the_countdown_on")
{
    auto program = Program {};
    auto& p = program;
    // Everything that calls or throws, in the body of a loop.
    auto const three = [&] {
        return p.literal(I64, "3");
    };
    auto const text =
        p.toText(p.arith(Mul, p.arith(Pow, p.arith(Div, three(), p.literal(I64, "2")), three()), three()));
    auto const isLess = p.compare(Lt, text, p.literal(Str, "x"));
    auto const isEqual =
        p.compare(Eq, p.toText(p.arith(Mod, p.literal(F64, "1"), p.literal(F64, "2"))), p.literal(Str, ""));
    auto const body = p.node(IfExpr {}, p.unit, { isLess, p.println(isEqual), p.unreachable(p.unit) });
    p.statements.push_back(p.node(ForRangeExpr { .local = LocalId { 0 }, .name = "n" },
                                  p.unit,
                                  { p.literal(I64, "1"), p.literal(I64, "1"), p.literal(I64, "2"), body }));
    auto const module = decodedModule(compiled(program));
    CHECK(countOf(module, { wasm::Opcode::Call }) > 5);
    CHECK(countOf(module, { wasm::Opcode::Throw }) > 5);
    CHECK_THAT(forgottenCountdowns(module), IsEmpty());
}

// ---- Strings

TEST_CASE("Trees.concat_builds_one_string")
{
    auto program = Program {};
    auto const textOfNumber = [&](std::string const& number) {
        return program.toText(program.literal(I64, number));
    };
    auto const concat = program.use("concat", program.fun({ program.str, program.str }, program.str), 2, {});
    auto const join = [&](ExprId left, ExprId right) {
        return program.callOf(concat, program.str, { left, right });
    };
    // Three deep, to both sides.
    program.print(join(join(join(textOfNumber("1"), program.literal(Str, "ü")), textOfNumber("2")),
                       join(program.literal(Str, "-"), textOfNumber("3"))));
    auto const module = decodedModule(compiled(program));
    using enum wasm::Opcode;
    CHECK(countOf(module, { ArrayNew, ArrayNewDefault, ArrayNewFixed, ArrayNewData }) == 0);
    auto const newString = importedAs(module, wasm::ExternKind::Func, "new_string");
    REQUIRE(newString.has_value());
    CHECK(std::ranges::count_if(module.code.back().body,
                                [&](wasm::Instruction const& instruction) {
                                    return instruction.opcode == Call && instruction.a == *newString;
                                })
          == 1);
}

TEST_CASE("Trees.equal_strings_share_a_segment")
{
    auto program = Program {};
    for (auto const* const text: { "same", "other", "same", "", "same" })
        program.print(program.literal(Str, text));
    auto const module = decodedModule(compiled(program));
    CHECK(module.data.size() == 3);
}

namespace
{

/// Adds statements that give the new top-level value `text` as many times the letter x as two to the power of
/// @p doublings.
BindingId addLongText(Program& program, std::string const& doublings)
{
    auto const concat = program.use("concat", program.fun({ program.str, program.str }, program.str), 2, {});
    auto const text = program.tree.addBinding(
        { .name = "text", .type = program.str, .generics = {}, .isMutable = true, .definition = Value {} });
    program.statements.push_back(
        program.node(InitTopLevelExpr { text }, program.unit, { program.literal(Str, "x") }));
    program.statements.push_back(
        program.node(ForRangeExpr { .local = LocalId { 0 }, .name = "n" },
                     program.unit,
                     { program.literal(I64, "1"),
                       program.literal(I64, "1"),
                       program.literal(I64, doublings),
                       program.node(AssignExpr { TopLevelRef { text } },
                                    program.unit,
                                    { program.callOf(concat,
                                                     program.str,
                                                     { program.topLevel(text, program.str),
                                                       program.topLevel(text, program.str) }) }) }));
    return text;
}

} // namespace

TEST_CASE("Trees.long_strings")
{
    constexpr auto Mebibyte = std::size_t { 1 } << 20;
    auto program = Program {};
    auto& p = program;
    auto const text = addLongText(program, "20");
    // They differ from it in nothing and in the last byte.
    p.print(p.compare(Eq, p.topLevel(text, p.str), p.literal(Str, std::string(Mebibyte, 'x'))));
    p.print(p.compare(Lt, p.topLevel(text, p.str), p.literal(Str, std::string(Mebibyte - 1, 'x') + 'y')));
    p.print(p.topLevel(text, p.str));
    auto const module = compiled(program);
    // Only compiled, as the interpreter needs seconds to compare them.
    auto& machine = machineFor(Setups[0]);
    machine.host.reset();
    auto const ending = machine.session->run(module);
    CHECK((ending && std::holds_alternative<Completed>(*ending)));
    // Not compared as text: a failure would print it.
    CHECK((machine.host.output == "true\ntrue\n" + std::string(Mebibyte, 'x') + "\n"));
    CHECK(machine.host.errors.empty());
}

TEST_CASE("Trees.concat_of_more_than_an_array_can_hold")
{
    // 64 parts of 64 MiB: their length is 2^32, which is 0 in 32 bits.
    auto program = Program {};
    auto& p = program;
    auto const text = addLongText(program, "26");
    auto const concat = p.use("concat", p.fun({ p.str, p.str }, p.str), 2, {});
    auto whole = p.topLevel(text, p.str);
    for ([[maybe_unused]] auto const part: std::views::iota(1, 64))
        whole = p.callOf(concat, p.str, { whole, p.topLevel(text, p.str) });
    p.print(p.compare(Eq, whole, p.literal(Str, "")));
    machineFor(Setups[0]).run(compiled(program),
                              { .output = "", .ending = runtime::Abandoned { .reason = "out of memory" } });
}

// ---- Lists and objects

TEST_CASE("Trees.large_values_are_compared_and_printed")
{
    // Two lists of a million elements, and two values nested a hundred thousand deep. Neither fits on the
    // stack of calls. The texts are too long to look at, so only their lengths are.
    auto program = Program {};
    auto& p = program;
    auto const nest = p.named("", "Nest");
    p.tree.addTypeDecl(
        { .module = "",
          .name = "Nest",
          .closedBy = std::nullopt,
          .definition = UnionDecl { { { .name = "End", .fields = {} },
                                      { .name = "Deep", .fields = { { .name = "", .type = nest } } } } } });
    auto const elements = p.list(p.variable(0));
    auto const range = p.use("range", p.fun({ p.variable(0), p.variable(0) }, elements), 2);
    auto const byteLength = p.use("byte_length", p.fun({ p.str }, p.i64), 1, {});
    auto const number = [&](std::string const& text) {
        return p.literal(I64, text);
    };
    auto const let = [&](uint32_t local, ExprId value) {
        return p.node(
            LetExpr { .local = LocalId { local }, .name = "v", .isMutable = true }, p.unit, { value });
    };
    auto const deepen = [&](uint32_t local, uint32_t counter) {
        auto const deeper = p.node(CaseExpr { "Deep" }, nest, { p.local(local, nest) });
        return p.node(ForRangeExpr { .local = LocalId { counter }, .name = "n" },
                      p.unit,
                      { number("1"),
                        number("1"),
                        number("100000"),
                        p.node(AssignExpr { LocalRef { LocalId { local } } }, p.unit, { deeper }) });
    };
    auto const list = [&] {
        return p.callOf(range, p.list(p.i64), { number("1"), number("1000000") }, { p.i64 });
    };
    auto const lengthOfText = [&](uint32_t local, TypeId type) {
        return p.println(p.callOf(byteLength, p.i64, { p.toText(p.local(local, type)) }));
    };
    auto const isEqual = [&](uint32_t left, uint32_t right, TypeId type) {
        return p.println(p.compare(Eq, p.local(left, type), p.local(right, type)));
    };
    p.statements.push_back(p.block(
        { let(0, list()), let(1, list()), isEqual(0, 1, p.list(p.i64)), lengthOfText(0, p.list(p.i64)) }));
    p.statements.push_back(p.block({ let(2, p.node(CaseExpr { "End" }, nest)),
                                     let(3, p.node(CaseExpr { "End" }, nest)),
                                     deepen(2, 4),
                                     deepen(3, 5),
                                     isEqual(2, 3, nest),
                                     lengthOfText(2, nest) }));
    // Only compiled, and without a collection at every question for Ctrl-C, which would take minutes.
    auto machine = Machine { { .name = "compiled",
                               .engine = runtime::EngineKind::Compiled,
                               .collectGarbage = runtime::GarbageCollection::WhenNeeded } };
    machine.run(compiled(program), { .output = "true\n7888896\ntrue\n500003\n" });
}

TEST_CASE("Trees.range_of_every_type")
{
    auto program = Program {};
    auto& p = program;
    auto const elements = p.list(p.variable(0));
    auto const range = p.use("range", p.fun({ p.variable(0), p.variable(0) }, elements), 2);
    auto expected = Expected {};
    for (auto const& [name, least, most]: wholeTypes())
    {
        // One function for each type prints all its ranges.
        auto const type = p.primitive(name);
        auto const list = p.callOf(range, p.list(type), { p.local(0, type), p.local(1, type) }, { type });
        auto const loop = p.node(ForListExpr { .local = LocalId { 2 }, .name = "n" },
                                 p.unit,
                                 { list, p.println(p.local(2, type)) });
        auto const print = p.function("print", { Program::param(0, type), Program::param(1, type) }, loop);
        auto const add =
            [&](std::string const& first, std::string const& last, std::vector<std::string> const& numbers) {
                auto const title = std::format("{} {}..{}", primitiveInfo(name).name, first, last);
                p.print(p.literal(Str, title));
                p.statements.push_back(p.callOf(
                    TopLevelRef { print }, p.unit, { p.literal(name, first), p.literal(name, last) }));
                expected.output += title + "\n";
                for (auto const& number: numbers)
                    expected.output += number + "\n";
            };
        auto const isSigned = primitiveInfo(name).numberClass == NumberClass::Signed;
        auto const second = isSigned ? std::to_string(std::stoll(least) + 1) : std::string { "1" };
        auto const beforeLast = std::to_string(std::stoull(most) - 1);
        add(least, second, { least, second });
        add(least, least, { least });
        add(beforeLast, most, { beforeLast, most });
        add(most, most, { most });
        add(most, least, {});
        add("7", "6", {});
        if (isSigned)
            add("-1", "1", { "-1", "0", "1" });
    }
    auto const module = compiled(program);
    for (auto const& setup: Setups)
    {
        INFO(setup.name);
        machineFor(setup).run(module, expected);
    }
}

TEST_CASE("Trees.long_literal")
{
    // Isoline does not compile a function that builds as many elements one by one.
    constexpr auto Count = 5000;
    auto program = Program {};
    auto& p = program;
    auto const numbers = p.list(p.i64);
    auto elements = std::vector<ExprId> {};
    for (auto const number: std::views::iota(0, Count))
        elements.push_back(p.literal(I64, std::to_string(number * -3)));
    auto const setSum = p.node(AssignExpr { LocalRef { LocalId { 1 } } },
                               p.unit,
                               { p.arith(Add, p.local(1, p.i64), p.local(2, p.i64)) });
    auto const last =
        p.node(IndexExpr {}, p.i64, { p.local(0, numbers), p.literal(I64, std::to_string(Count - 1)) });
    p.statements.push_back(p.block(
        { p.node(LetExpr { .local = LocalId { 0 }, .name = "list" },
                 p.unit,
                 { p.node(ListExpr {}, numbers, elements) }),
          p.node(LetExpr { .local = LocalId { 1 }, .name = "sum", .isMutable = true },
                 p.unit,
                 { p.literal(I64, "0") }),
          p.node(
              ForListExpr { .local = LocalId { 2 }, .name = "n" }, p.unit, { p.local(0, numbers), setSum }),
          p.println(p.local(1, p.i64)),
          p.println(last) }));
    auto const module = compiled(program);
    for (auto const& setup: Setups)
    {
        INFO(setup.name);
        machineFor(setup).run(module, { .output = "-37492500\n-14997\n" });
    }
}

TEST_CASE("Trees.a_million_elements")
{
    // Builds a list of a million numbers with `range` and one with `::`. Nothing may recurse over them, not
    // even the collector, which with this little memory has to run several times while they grow.
    constexpr auto Mebibyte = uint64_t { 1 } << 20;
    auto program = Program {};
    auto& p = program;
    auto const numbers = p.list(p.i64);
    auto const elements = p.list(p.variable(0));
    auto const range = p.use("range", p.fun({ p.variable(0), p.variable(0) }, elements), 2);
    auto const length = p.use("length", p.fun({ elements }, p.i64), 1);
    auto const million = [&] {
        return p.literal(I64, "1000000");
    };
    auto const one = [&] {
        return p.literal(I64, "1");
    };
    auto const list = [&] {
        return p.local(1, numbers);
    };
    auto const printLength = [&] {
        return p.println(p.callOf(length, p.i64, { list() }, { p.i64 }));
    };
    auto const setList = [&](ExprId value) {
        return p.node(AssignExpr { LocalRef { LocalId { 1 } } }, p.unit, { value });
    };
    auto const prepend = setList(p.node(CaseExpr { "::" }, numbers, { p.local(2, p.i64), list() }));
    p.statements.push_back(
        p.block({ p.node(LetExpr { .local = LocalId { 1 }, .name = "list", .isMutable = true },
                         p.unit,
                         { p.callOf(range, numbers, { one(), million() }, { p.i64 }) }),
                  printLength(),
                  setList(p.node(ListExpr {}, numbers)),
                  p.node(ForRangeExpr { .local = LocalId { 2 }, .name = "n" },
                         p.unit,
                         { one(), one(), million(), prepend }),
                  printLength() }));
    auto const module = compiled(program);

    // Only compiled, as the interpreter needs minutes.
    auto host = TestHost {};
    auto limits = runtime::defaultLimits();
    limits.maxGcHeapBytes = 192 * Mebibyte;
    auto session =
        runtime::Session::create({ .engine = runtime::EngineKind::Compiled, .limits = limits }, host);
    REQUIRE(session.has_value());
    auto const ending = session->run(module);
    REQUIRE(ending.has_value());
    CHECK(describe(*ending) == "completed");
    CHECK(host.output == "1000000\n1000000\n");
    CHECK(host.errors.empty());
}

// ---- Marks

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

// ---- Defects

namespace
{

/// Compiles a tree that is refused.
/// @return Why.
CompileError refusal(Program& program)
{
    program.main(program.statements);
    auto const module = compile(program.tree, {});
    REQUIRE_FALSE(module.has_value());
    return module.error();
}

} // namespace

TEST_CASE("Trees.invalid_trees_are_refused")
{
    // Each would give a wrong module, or one that Isoline does not load.
    auto program = Program {};
    auto const unmarked = [&](ExprKind kind, TypeId type, std::vector<ExprId> children) {
        return program.tree.addExpr({ .kind = std::move(kind),
                                      .type = type,
                                      .range = Program::Range,
                                      .children = std::move(children),
                                      .marks = {} });
    };
    auto const refused = [&](ExprId id) {
        program.print(id);
        program.main(program.statements);
        auto const messages = program.messages();
        REQUIRE(!messages.empty());
        auto const error = refusal(program);
        CHECK(error.message == "invalid tree: " + messages.front());
        CHECK(error.range == program.tree.expr(id).range);
    };
    SECTION("a narrowing conversion without its mark")
    {
        refused(unmarked(ConvertExpr {}, program.primitive(I8), { program.literal(I64, "300") }));
    }
    SECTION("arithmetic without its mark")
    {
        refused(unmarked(ArithExpr { Add }, program.i64, { program.integer(), program.integer() }));
    }
    SECTION("more arguments than parameters")
    {
        auto const f =
            program.function("f", { Program::param(0, program.i64) }, program.local(0, program.i64));
        refused(
            program.callOf(TopLevelRef { f }, program.i64, { program.integer("1"), program.integer("2") }));
    }
    SECTION("arithmetic on strings")
    {
        refused(program.arith(Add, program.text(), program.text()));
    }
    SECTION("a local that nothing binds")
    {
        refused(program.local(7, program.i64));
    }
    SECTION("a built-in with more parameters than its type")
    {
        // A mistake in a declaration has no place.
        program.builtin("println", program.fun({ program.i64 }, program.unit), 2);
        program.main({});
        auto const error = refusal(program);
        CHECK(error.message == "invalid tree: " + program.messages().at(0));
        CHECK(error.range == std::nullopt);
    }
}

TEST_CASE("Trees.defects_become_errors")
{
    // Only the catalogue of built-ins knows that these trees are wrong.
    auto program = Program {};
    SECTION("a built-in with other marks than the compiler knows")
    {
        auto const wrong = program.use(
            "println", program.fun({ program.variable(0) }, program.unit), 1, { {} }, { Overflow });
        program.statements.push_back(program.generic(wrong, program.unit, { program.literal(I64, "1") }));
        CHECK_THAT(refusal(program).message, ContainsSubstring("'println' has other marks"));
    }
    SECTION("a built-in for integers with another type")
    {
        program.print(program.shift("shiftLeft", program.toText(program.integer()), program.integer()));
        CHECK(refusal(program).message
              == "this is a defect of the compiler: an operation on numbers has another type");
    }
    SECTION("an exception of the standard library")
    {
        auto const range = program.use(
            "range", program.fun({ program.variable(0), program.variable(0) }, program.variable(0)), 2);
        program.print(program.generic(range, program.i64, { program.integer(), program.integer() }));
        CHECK_THAT(refusal(program).message, StartsWith("this is a defect of the compiler: "));
    }
    SECTION("a built-in for integers with a number type that is none")
    {
        auto const type = GENERATE(Bool, F32, F64);
        program.print(program.shift(
            "shiftRight", program.literal(type, type == Bool ? "true" : "1"), program.integer()));
        CHECK(refusal(program).message
              == "this is a defect of the compiler: an operation on integers has another type");
    }
}

TEST_CASE("Trees.module_name")
{
    auto const nameOf = [](FileKind kind, std::string const& file) {
        auto program = Program { kind, file };
        return compiled(program).name;
    };
    CHECK(nameOf(FileKind::Script, "dir/tools.endo").empty());
    auto session = Program { FileKind::Session, "prompt", "session:name" };
    CHECK(compiled(session).name == "session:name");
    CHECK(nameOf(FileKind::Module, "tools.endo") == "tools");
    CHECK(nameOf(FileKind::Module, "some.dir/my.tools.endo") == "my.tools");
    CHECK(nameOf(FileKind::Module, "tools") == "tools");
}

// ---- Parts that trees cannot reach yet

namespace
{

/// Writes a module by hand whose program prints the parts of objects.
class ObjectPrinter
{
  public:
    /// @param program The tree with the types and expressions; must outlive this object.
    /// @param types The types of the runtime module; must outlive this object.
    ObjectPrinter(Program& program, RuntimeTypes const& types):
        _program { program },
        _module { program.tree, _proofs, types, _builder },
        _code { _builder.addFunction(_module.runtimeType("program"), "main") },
        _lowering { _module, _code, Representation {} }
    {
        _builder.exportAs("main", _code.ref());
    }

    /// Prints a line of each: the kind, the names of type and case, the number of the case, the names of the
    /// fields, and their values as `unpack` gives them.
    /// @param object The expression.
    void print(ExprId object)
    {
        auto const type = _program.tree.expr(object).type;
        auto const text = representationOf(_module, _program.str).value();
        auto const small = representationOf(_module, _program.primitive(I32)).value();
        auto const fieldCount = countFields(object);
        auto const representation = representationOf(_module, type).value();
        auto const value = _code.temporary(representation.value);
        auto const lowered = _lowering.lower(object);
        INFO((lowered ? std::string {} : lowered.error().message));
        REQUIRE(lowered.has_value());
        _code.emit(wasm::Opcode::LocalSet, value);

        auto const read = [&](DescriptorField field) {
            _code.emit(wasm::Opcode::LocalGet, value);
            _code.emit(wasm::Opcode::StructGet, _module.runtimeType("object"), 0);
            _code.emit(wasm::Opcode::StructGet,
                       _module.runtimeType("descriptor"),
                       uint32_t { std::to_underlying(field) });
        };
        read(DescriptorField::Kind);
        println(small);
        read(DescriptorField::TypeName);
        println(text);
        read(DescriptorField::CaseName);
        println(text);
        read(DescriptorField::CaseNumber);
        println(small);
        for (auto const index: std::views::iota(uint32_t { 0 }, fieldCount))
        {
            read(DescriptorField::FieldNames);
            _code.constI32(static_cast<int32_t>(index));
            _code.emit(wasm::Opcode::ArrayGet, _module.runtimeType("strings"));
            println(text);
        }
        for (auto const index: std::views::iota(uint32_t { 0 }, fieldCount))
        {
            _code.emit(wasm::Opcode::LocalGet, value);
            read(DescriptorField::Unpack);
            _code.emit(wasm::Opcode::CallRef, _module.runtimeType("unpack"));
            _code.constI32(static_cast<int32_t>(index));
            _code.emit(wasm::Opcode::ArrayGet, _module.runtimeType("values"));
            println({ .layout = Layout::Generic, .value = GenericValue });
        }
        // No more names or values than fields.
        read(DescriptorField::FieldNames);
        _code.emit(wasm::Opcode::ArrayLen);
        println(small);
        _code.emit(wasm::Opcode::LocalGet, value);
        read(DescriptorField::Unpack);
        _code.emit(wasm::Opcode::CallRef, _module.runtimeType("unpack"));
        _code.emit(wasm::Opcode::ArrayLen);
        println(small);
    }

    /// @return The module.
    CompiledModule finish()
    {
        return { .name = {},
                 .file = "objects.endo",
                 .bytes = wasm::encodeModule(_builder.finish()),
                 .positions = {},
                 .localNames = {},
                 .marks = {} };
    }

  private:
    /// How many fields the object has that @p object builds.
    [[nodiscard]] uint32_t countFields(ExprId object) const
    {
        return static_cast<uint32_t>(_program.tree.expr(object).children.size());
    }

    void println(Representation const& from)
    {
        changeRepresentation(_module, _code, from, { .layout = Layout::Generic, .value = GenericValue });
        _code.emit(wasm::Opcode::Call, _module.runtimeFunction("println"));
    }

    Program& _program;
    ProofTable _proofs;
    ModuleBuilder _builder;
    ModuleContext _module;
    FunctionBuilder& _code;
    Lowering _lowering;
};

} // namespace

TEST_CASE("Objects.descriptors_and_fields")
{
    auto const types = RuntimeTypes::read(runtime::runtimeModule());
    REQUIRE(types.has_value());
    auto program = Program {};
    auto& p = program;
    // Two structs that look the same to WebAssembly, with other boxes.
    for (auto const& [name, first, second]:
         { std::tuple { "Signed", I8, I32 }, std::tuple { "Unsigned", U8, U32 } })
        p.tree.addTypeDecl(
            { .module = "",
              .name = name,
              .closedBy = std::nullopt,
              .definition = RecordDecl { { { .name = "first", .type = p.primitive(first) },
                                           { .name = "second", .type = p.primitive(second) } } } });
    p.tree.addTypeDecl(
        { .module = "",
          .name = "Mixed",
          .parameters = 1,
          .closedBy = std::nullopt,
          .definition = UnionDecl { { { .name = "Empty", .fields = {} },
                                      { .name = "Full",
                                        .fields = { { .name = "größe", .type = p.f32 },
                                                    { .name = "", .type = p.variable(0) },
                                                    { .name = "flag", .type = p.boolean } } } } } });
    auto const mixed = p.named("", "Mixed", { p.u8 });

    auto printer = ObjectPrinter { program, *types };
    auto expected = Expected {};
    auto const add = [&](ExprId object, std::string_view lines) {
        printer.print(object);
        expected.output += lines;
    };
    auto const option = p.option(p.i64);
    auto const result = p.result(p.i64, p.str);
    add(p.node(TupleExpr {}, p.tuple({ p.i64, p.str }), { p.literal(I64, "1"), p.literal(Str, "a") }),
        "0\n\n\n0\n\n\n1\na\n2\n2\n");
    add(p.node(TupleExpr {},
               p.tuple({ p.u8, p.unit, p.f32 }),
               { p.literal(U8, "255"), p.literal(Unit, "()"), p.literal(F32, "0.1") }),
        "0\n\n\n0\n\n\n\n255\n()\n0.1\n3\n3\n");
    add(p.node(CaseExpr { "Some" }, option, { p.literal(I64, "7") }), "2\noption\nSome\n0\n\n7\n1\n1\n");
    add(p.node(CaseExpr { "None" }, option), "2\noption\nNone\n1\n0\n0\n");
    add(p.node(CaseExpr { "Ok" }, result, { p.literal(I64, "8") }), "2\nresult\nOk\n0\n\n8\n1\n1\n");
    add(p.node(CaseExpr { "Error" }, result, { p.literal(Str, "e") }), "2\nresult\nError\n1\n\ne\n1\n1\n");
    add(p.node(RecordExpr { { "second", "first" } },
               p.named("", "Signed"),
               { p.literal(I32, "-2"), p.literal(I8, "-1") }),
        "1\nSigned\n\n0\nfirst\nsecond\n-1\n-2\n2\n2\n");
    add(p.node(RecordExpr { { "first", "second" } },
               p.named("", "Unsigned"),
               { p.literal(U8, "255"), p.literal(U32, "4294967295") }),
        "1\nUnsigned\n\n0\nfirst\nsecond\n255\n4294967295\n2\n2\n");
    add(p.node(CaseExpr { "Empty" }, mixed), "2\nMixed\nEmpty\n0\n0\n0\n");
    add(p.node(CaseExpr { "Full" },
               mixed,
               { p.literal(F32, "0.5"), p.literal(U8, "200"), p.literal(Bool, "true") }),
        "2\nMixed\nFull\n1\ngröße\n\nflag\n0.5\n200\ntrue\n3\n3\n");

    auto const module = printer.finish();
    for (auto const& setup: Setups)
    {
        INFO(setup.name);
        machineFor(setup).run(module, expected);
    }
}

TEST_CASE("Objects.date_times")
{
    // Written by hand, as only built-in functions make a DateTime. Printing and ordering go by `epoch`, so
    // the other fields are left at 0.
    auto const examples = std::vector<std::pair<int64_t, std::string_view>> {
        { 0, "1970-01-01 00:00:00" },
        { -1, "1969-12-31 23:59:59" },
        { 1700000000, "2023-11-14 22:13:20" },
        { 253402300800, "10000-01-01 00:00:00" },
        { -62167219200, "0000-01-01 00:00:00" },
        { -62167219201, "-0001-12-31 23:59:59" },
        { 951782400, "2000-02-29 00:00:00" },
        { -2203891200, "1900-03-01 00:00:00" },
        { 9223372036854775807, "292277026596-12-04 15:30:07" },
        { std::numeric_limits<int64_t>::min(), "-292277022657-01-27 08:29:52" },
    };
    auto const types = RuntimeTypes::read(runtime::runtimeModule());
    REQUIRE(types.has_value());
    auto program = Program {};
    auto fields = std::vector<Field> {};
    for (auto const* const name: { "year", "month", "day", "hour", "minute", "second", "epoch" })
        fields.push_back({ .name = name, .type = program.i64 });
    program.tree.useType({ .module = "builtin",
                           .name = "DateTime",
                           .closedBy = std::nullopt,
                           .definition = RecordDecl { fields } });
    auto const proofs = ProofTable {};
    auto builder = ModuleBuilder {};
    auto module = ModuleContext { program.tree, proofs, *types, builder };
    auto& code = builder.addFunction(module.runtimeType("program"), "main");
    builder.exportAs("main", code.ref());
    auto const form = formsOf(module, program.named("builtin", "DateTime")).front();
    auto const push = [&](int64_t epoch) {
        code.emit(wasm::Opcode::GlobalGet, module.objects().descriptor(form).value());
        for ([[maybe_unused]] auto const other: std::views::iota(0, 6))
            code.constI64(0);
        code.constI64(epoch);
        code.emit(wasm::Opcode::StructNew, form.layout.type);
    };
    auto expected = Expected {};
    for (auto const& [epoch, text]: examples)
    {
        push(epoch);
        code.emit(wasm::Opcode::Call, module.runtimeFunction("println"));
        expected.output += std::format("{}\n", text);
    }
    push(-1);
    push(0);
    code.emit(wasm::Opcode::Call, module.runtimeFunction("order_values"));
    changeRepresentation(module,
                         code,
                         representationOf(module, program.primitive(I32)).value(),
                         { .layout = Layout::Generic, .value = GenericValue });
    code.emit(wasm::Opcode::Call, module.runtimeFunction("println"));
    expected.output += "1\n";

    auto const compiledModule = CompiledModule { .name = {},
                                                 .file = "dates.endo",
                                                 .bytes = wasm::encodeModule(builder.finish()),
                                                 .positions = {},
                                                 .localNames = {},
                                                 .marks = {} };
    for (auto const& setup: Setups)
    {
        INFO(setup.name);
        machineFor(setup).run(compiledModule, expected);
    }
}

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
        machineFor(setup).run(compiledModule, { .output = "2\n4\n6\n7\n8\n9\n" });
    }
}
