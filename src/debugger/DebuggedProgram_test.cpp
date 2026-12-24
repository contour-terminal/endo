// SPDX-License-Identifier: Apache-2.0
#include <core/platform/NativeFileSystem.hpp>
#include <core/platform/ProcessEnvironment.hpp>
#include <core/platform/WorkingDirectory.hpp>
#include <core/platform/testing/InMemoryFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <debugger/DebuggedProgram.hpp>

using namespace endo::debugger;
using namespace std::chrono_literals;

namespace
{
/// How long a test waits for something that has to come.
constexpr auto Patience = 60s;

/// Whether whoever prints has to wait.
enum class Hold : uint8_t
{
    No,
    Yes,
};

/// Keeps the events, and lets a test wait for them.
class Listener final: public IDebugEvents
{
  public:
    void onStopped(Stop const& stop) noexcept override
    {
        auto const lock = std::scoped_lock { _mutex };
        _next = stop;
        _changed.notify_all();
    }

    void onOutput(OutputKind kind, std::string_view text) noexcept override
    {
        auto lock = std::unique_lock { _mutex };
        (kind == OutputKind::Output ? _output : _errors) += text;
        _changed.notify_all();
        _changed.wait(lock, [&] { return _hold == Hold::No; });
    }

    void onEnded(ProgramEnd const& end) noexcept override
    {
        auto const lock = std::scoped_lock { _mutex };
        _end = end;
        ++_ends;
        _changed.notify_all();
    }

    /// Holds the program where it prints, or lets it go on.
    void holdOutput(Hold hold)
    {
        auto const lock = std::scoped_lock { _mutex };
        _hold = hold;
        _changed.notify_all();
    }

    /// Waits for the next stop, or the end.
    /// @return The stop; nothing if the program ended.
    std::optional<Stop> nextStop()
    {
        auto lock = std::unique_lock { _mutex };
        REQUIRE(_changed.wait_for(lock, Patience, [&] { return _next || _end; }));
        return std::exchange(_next, std::nullopt);
    }

    /// Waits for a text in the output.
    void waitForOutput(std::string_view text)
    {
        auto lock = std::unique_lock { _mutex };
        REQUIRE(_changed.wait_for(lock, Patience, [&] { return _output.contains(text); }));
    }

    std::string output()
    {
        auto const lock = std::scoped_lock { _mutex };
        return _output;
    }

    std::string errors()
    {
        auto const lock = std::scoped_lock { _mutex };
        return _errors;
    }

    std::optional<ProgramEnd> end()
    {
        auto const lock = std::scoped_lock { _mutex };
        return _end;
    }

    int ends()
    {
        auto const lock = std::scoped_lock { _mutex };
        return _ends;
    }

  private:
    std::mutex _mutex;
    std::condition_variable _changed;
    std::optional<Stop> _next;
    std::string _output;
    std::string _errors;
    std::optional<ProgramEnd> _end;
    int _ends = 0;
    Hold _hold = Hold::No;
};

/// The external program that debugged programs run, as they write its path.
std::string testProgram()
{
    return std::filesystem::path { ENDO_TEST_PROGRAM }.generic_string();
}

// Windows needs a drive for an absolute path.
#if defined(_WIN32)
constexpr auto File = std::string_view { "C:/work/program.endo" };
constexpr auto OtherFile = std::string_view { "C:/work/other.endo" };
#else
constexpr auto File = std::string_view { "/work/program.endo" };
constexpr auto OtherFile = std::string_view { "/work/other.endo" };
#endif

/// What programs run on, and who hears of them.
struct World
{
    /// @param source The program.
    /// @param file What its file is called.
    explicit World(std::string source, std::filesystem::path const& file = File)
    {
        files.addFile(file, std::move(source));
    }

    /// Launches a program.
    std::expected<std::unique_ptr<IDebugSession>, std::vector<std::string>> launch(
        std::filesystem::path const& file = File, StopAtStart stop = StopAtStart::No)
    {
        auto launcher = DebugLauncher {
            { .variables = *variables, .directory = *directory, .files = files, .endoProgram = "endo" }
        };
        return launcher.launch({ .program = file, .arguments = {}, .moduleFolders = {}, .stopAtStart = stop },
                               events);
    }

    core::platform::testing::InMemoryFileSystem files;
    std::unique_ptr<core::platform::ProcessEnvironment> variables =
        core::platform::nativeProcessEnvironment();
    std::unique_ptr<core::platform::WorkingDirectory> directory = core::platform::nativeWorkingDirectory();
    Listener events;
};

/// A program under the debugger, and who uses it.
class Debugged
{
  public:
    /// @param source The program.
    /// @param stop Whether it stops at its start.
    explicit Debugged(std::string source, StopAtStart stop = StopAtStart::No):
        Debugged { File, std::move(source), stop }
    {
    }

    /// @param file A file of this computer to run.
    explicit Debugged(std::filesystem::path const& file, StopAtStart stop):
        Debugged { file, *core::platform::NativeFileSystem::instance().readFile(file), stop }
    {
    }

    IDebugSession& session() { return *_session; }

    Listener& events() { return _world.events; }

    /// Sets breakpoints.
    /// @return The lines that they are at; 0 for one that has none.
    std::vector<uint32_t> breakAt(std::vector<uint32_t> const& lines)
    {
        auto result = std::vector<uint32_t> {};
        for (auto const& each: _session->setBreakpoints(_file, lines))
            result.push_back(each.line.value_or(0));
        return result;
    }

    /// The line on which the innermost function stands.
    uint32_t line()
    {
        auto const page = _session->stack(0, 1);
        REQUIRE(page.has_value());
        REQUIRE(page->frames.size() == 1);
        return page->frames.front().place.value_or(SourcePlace {}).line;
    }

    /// Goes on to the next stop.
    /// @return Its line; nothing if the program ended.
    std::optional<uint32_t> go(ResumeKind kind)
    {
        REQUIRE(_session->resume(kind).has_value());
        return _world.events.nextStop().transform([&](Stop const&) { return line(); });
    }

    /// Steps to the end.
    /// @return All lines at which it stopped.
    std::vector<uint32_t> walk(ResumeKind kind)
    {
        REQUIRE(_session->start().has_value());
        auto lines = std::vector<uint32_t> {};
        if (!_world.events.nextStop())
            return lines;
        lines.push_back(line());
        while (auto const next = go(kind))
            lines.push_back(*next);
        return lines;
    }

  private:
    Debugged(std::filesystem::path file, std::string source, StopAtStart stop):
        _file { std::move(file) }, _world { std::move(source), _file }
    {
        auto launched = _world.launch(_file, stop);
        if (!launched)
            FAIL(launched.error().front());
        _session = *std::move(launched);
    }

    std::filesystem::path _file;
    World _world;
    std::unique_ptr<IDebugSession> _session;
};

using Lines = std::vector<uint32_t>;
} // namespace

// ---- Where a person sees the program stop

TEST_CASE("Debugger.steps_stop_where_a_person_expects_it")
{
    // Programs of the documentation. A change of one of them changes the numbers here.
    struct Row
    {
        std::string_view file; ///< Below `tests/`.
        Lines over;            ///< The lines with "step over".
        Lines into;            ///< Those with "step in"; empty if they are not looked at.
    };

    auto const row = GENERATE(values<Row>({
        // The header of a `for` once, its body at every turn; `continue` and `break`.
        { "docs/loops.endo", { 15, 16, 16, 20, 21, 22, 23, 21, 21, 22, 23, 21, 22, 27, 28, 28 }, {} },
        // The condition of a `while` at every turn.
        { "docs/average.endo", { 19, 22 }, { 19, 12, 13, 15, 16, 22, 12, 13 } },
        { "docs/branches.endo",
          { 22, 25, 28, 29, 30 },
          { 22, 14, 16, 17, 25, 14, 16, 19, 20, 28, 14, 16, 17, 29, 30 } },
        { "docs/patterns.endo",
          { 24, 27, 37 },
          { 24, 18, 19, 27, 18, 19, 20, 21, 37, 32, 33, 32, 33, 34, 32, 33, 34, 35 } },
        // A chain in the order in which it runs; a lambda once for each element.
        { "docs/pipelines.endo",
          { 13, 15, 16, 17, 18, 19, 22 },
          { 13, 15, 16, 16, 16, 16, 16, 17, 18, 19, 22, 22 } },
        // `use`, whose closing is not shown.
        { "docs/open_files.endo", { 13, 21, 24, 27, 28, 32 }, { 13, 21, 15, 24, 18, 19, 27, 28, 32 } },
        // `?` leaves the function.
        { "docs/passing_errors_on.endo", { 17, 20 }, { 17, 12, 13, 14, 14, 15, 20, 12, 13, 14, 14 } },
        // `try` with a handler, and with `finally`.
        { "docs/try_with.endo", { 17, 28 }, { 17, 14, 14, 15, 28, 23, 24, 26 } },
        { "docs/own_errors.endo",
          { 28 },
          { 28, 23, 17, 18, 19, 24, 23, 17, 18, 24, 25, 26, 23, 17, 18, 19, 20, 24, 25 } },
        // Sequences run where they are used.
        { "docs/sequences.endo", { 18, 22, 27, 28, 29, 28, 29, 28, 29, 28 }, {} },
    }));
    INFO(row.file);
    auto const file = std::filesystem::path { ENDO_TESTS_FOLDER } / row.file;
    CHECK(Debugged { file, StopAtStart::Yes }.walk(ResumeKind::StepOver) == row.over);
    if (!row.into.empty())
        CHECK(Debugged { file, StopAtStart::Yes }.walk(ResumeKind::StepIn) == row.into);
}

TEST_CASE("Debugger.steps_through_loops_in_loops_and_values_over_several_lines")
{
    auto const source = std::string { "uses console\n"                   // 1
                                      "let table =\n"                    // 2
                                      "    let rows = 2\n"               // 3
                                      "    let columns =\n"              // 4
                                      "        2\n"                      // 5
                                      "    rows * columns\n"             // 6
                                      "for row in 1..2 do\n"             // 7
                                      "    for column in 1..2 do\n"      // 8
                                      "        println (row * column)\n" // 9
                                      "    println row\n"                // 10
                                      "let mut left = 2\n"               // 11
                                      "while left > 0 do\n"              // 12
                                      "    left <- left - 1\n"           // 13
                                      "println table\n" };               // 14
    CHECK(Debugged { source, StopAtStart::Yes }.walk(ResumeKind::StepOver)
          == Lines { 3, 5, 6, 7, 8, 9, 9, 10, 8, 9, 9, 10, 11, 12, 13, 12, 13, 12, 14 });
}

TEST_CASE("Debugger.steps_into_a_lazy_value_where_it_is_computed")
{
    auto const source = std::string { "uses console\n"              // 1
                                      "let answer = lazy {\n"       // 2
                                      "    let six = 6\n"           // 3
                                      "    six * 7\n"               // 4
                                      "}\n"                         // 5
                                      "println answer\n"            // 6
                                      "println (force answer)\n"    // 7
                                      "println (force answer)\n" }; // 8
    CHECK(Debugged { source, StopAtStart::Yes }.walk(ResumeKind::StepOver) == Lines { 2, 6, 7, 8 });
    CHECK(Debugged { source, StopAtStart::Yes }.walk(ResumeKind::StepIn) == Lines { 2, 6, 7, 3, 4, 8 });
}

TEST_CASE("Debugger.finally_is_seen_on_both_ways")
{
    auto const source = std::string { "uses console\n"                           // 1
                                      "let risky (n: i64): result<i64, str> =\n" // 2
                                      "    try\n"                                // 3
                                      "        if n > 1 then\n"                  // 4
                                      "            Error \"big\"\n"              // 5
                                      "        else\n"                           // 6
                                      "            Ok n\n"                       // 7
                                      "    finally\n"                            // 8
                                      "        println \"cleanup\"\n"            // 9
                                      "let both (): result<i64, str> =\n"        // 10
                                      "    let first = (risky 1)?\n"             // 11
                                      "    let second = (risky 2)?\n"            // 12
                                      "    Ok (first + second)\n"                // 13
                                      "println (both ())\n"                      // 14
                                      "println \"end\"\n" };                     // 15
    CHECK(Debugged { source, StopAtStart::Yes }.walk(ResumeKind::StepIn)
          == Lines { 14, 11, 4, 7, 9, 12, 4, 5, 9, 15 });
}

// ---- Breakpoints

namespace
{
constexpr auto Calls = std::string_view { "uses console\n"              // 1
                                          "\n"                          // 2
                                          "let inner (n: i64): i64 =\n" // 3
                                          "    let twice = n * 2\n"     // 4
                                          "    twice + 1\n"             // 5
                                          "\n"                          // 6
                                          "let outer (n: i64): i64 =\n" // 7
                                          "    let first = inner n\n"   // 8
                                          "    first + inner first\n"   // 9
                                          "\n"                          // 10
                                          "for n in [1; 2] do\n"        // 11
                                          "    println (outer n)\n"     // 12
                                          "println \"end\"\n" };        // 13
}

TEST_CASE("Debugger.a_breakpoint_is_at_the_next_line_with_code")
{
    auto debugged = Debugged { std::string { Calls } };
    CHECK(debugged.breakAt({ 1, 5, 6, 14 }) == Lines { 4, 5, 8, 0 });
    auto const other = debugged.session().setBreakpoints(OtherFile, Lines { 1 });
    REQUIRE(other.size() == 1);
    CHECK(!other.front().line);
    CHECK(!other.front().message.empty());
}

TEST_CASE("Debugger.stops_at_breakpoints_as_often_as_they_run")
{
    auto debugged = Debugged { std::string { Calls } };
    auto const set = debugged.session().setBreakpoints(File, Lines { 5, 13 });
    REQUIRE(set.size() == 2);
    REQUIRE(debugged.session().start().has_value());
    for ([[maybe_unused]] auto const call: std::views::iota(0, 4))
    {
        CHECK(debugged.events().nextStop()
              == Stop { .reason = StopReason::Breakpoint, .breakpoint = set[0].id });
        CHECK(debugged.line() == 5);
        REQUIRE(debugged.session().resume(ResumeKind::Continue).has_value());
    }
    CHECK(debugged.events().nextStop() == Stop { .reason = StopReason::Breakpoint, .breakpoint = set[1].id });
    // Everything that was printed before is known.
    CHECK(debugged.events().output() == "10\n16\n");
    CHECK(!debugged.go(ResumeKind::Continue));
    CHECK(debugged.events().end() == ProgramEnd { .exitCode = 0, .message = {} });
}

TEST_CASE("Debugger.breakpoints_change_while_it_is_stopped_and_while_it_runs")
{
    auto debugged = Debugged { std::string { Calls } };
    debugged.breakAt({ 4 });
    REQUIRE(debugged.session().start().has_value());
    REQUIRE(debugged.events().nextStop());
    debugged.breakAt({ 13 });
    CHECK(debugged.go(ResumeKind::Continue) == 13);

    auto endless = Debugged { "uses console, diverge\nlet mut n = 0\nwhile true do\n    n <- n + 1\n"
                              "    if n == 1 then println \"runs\"\n" };
    REQUIRE(endless.session().start().has_value());
    endless.events().waitForOutput("runs");
    CHECK(endless.breakAt({ 4 }) == Lines { 4 });
    CHECK(endless.events().nextStop().has_value());
    CHECK(endless.line() == 4);
}

// ---- The stack, and steps out

TEST_CASE("Debugger.shows_who_called")
{
    auto debugged = Debugged { std::string { Calls } };
    debugged.breakAt({ 5 });
    REQUIRE(debugged.session().start().has_value());
    REQUIRE(debugged.events().nextStop());

    auto const page = debugged.session().stack(0, 10);
    REQUIRE(page.has_value());
    CHECK(page->total == 3);
    auto shown = std::vector<std::pair<std::string, uint32_t>> {};
    for (auto const& frame: page->frames)
        shown.emplace_back(frame.function, frame.place.value_or(SourcePlace {}).line);
    CHECK(
        shown
        == std::vector<std::pair<std::string, uint32_t>> { { "inner", 5 }, { "outer", 8 }, { "main", 12 } });
    CHECK(page->frames.front().place->file == File);
    CHECK(debugged.session().stack(1, 1)->frames == std::vector { page->frames.at(1) });
    CHECK(debugged.session().stack(3, 5)->frames.empty());
    CHECK(debugged.session().scopes(3) == std::unexpected { Refusal::NoSuchFrame });

    debugged.breakAt({});
    CHECK(debugged.go(ResumeKind::StepOut) == 8);
    CHECK(debugged.go(ResumeKind::StepOver) == 9);
    CHECK(debugged.go(ResumeKind::StepIn) == 4);
    CHECK(debugged.go(ResumeKind::StepOut) == 9);
    CHECK(debugged.go(ResumeKind::StepOut) == 12);
}

namespace
{
/// The variables of a frame as `name = text`, those of each scope behind its name.
std::vector<std::string> variablesOf(IDebugSession& session, uint32_t frame)
{
    auto const scopes = session.scopes(frame);
    REQUIRE(scopes.has_value());
    auto shown = std::vector<std::string> {};
    for (auto const& scope: *scopes)
    {
        shown.emplace_back(scope.kind == ScopeKind::Locals ? "locals" : "top level");
        auto const variables = session.variables(scope.variables, 0, 100);
        REQUIRE(variables.has_value());
        for (auto const& variable: *variables)
            shown.push_back(std::format("{} = {}", variable.name, variable.text));
    }
    return shown;
}

constexpr auto WithVariables = std::string_view { R"(uses console

let inner (n: i64): i64 =
    let doubled = n * 2
    doubled + 1

let outer (names: list<str>): i64 =
    let n = inner 5
    n

let first = 1
let result = outer ["a"; "b"; "c"]
println result
)" };
} // namespace

TEST_CASE("Debugger.shows_the_variables_of_each_frame")
{
    using Shown = std::vector<std::string>;
    auto debugged = Debugged { std::string { WithVariables } };
    debugged.breakAt({ 5, 13 });
    REQUIRE(debugged.session().start().has_value());
    REQUIRE(debugged.events().nextStop());

    CHECK(variablesOf(debugged.session(), 0)
          == Shown { "locals", "n = 5", "doubled = 10", "top level", "first = 1" });
    // The caller has no `n` yet.
    CHECK(variablesOf(debugged.session(), 1)
          == Shown { "locals", R"(names = ["a"; "b"; "c"])", "top level", "first = 1" });
    CHECK(variablesOf(debugged.session(), 2) == Shown { "top level", "first = 1" });

    CHECK(debugged.go(ResumeKind::Continue) == 13);
    CHECK(variablesOf(debugged.session(), 0) == Shown { "top level", "first = 1", "result = 11" });
}

TEST_CASE("Debugger.variables_end_when_the_program_goes_on")
{
    auto debugged = Debugged { std::string { WithVariables } };
    auto& session = debugged.session();
    debugged.breakAt({ 5 });
    REQUIRE(session.start().has_value());
    REQUIRE(debugged.events().nextStop());

    auto const locals = session.scopes(1).value().front().variables;
    auto const names = session.variables(locals, 0, 1).value().front().parts;
    REQUIRE(names != NoVariables);
    auto const page = session.variables(names, 1, 1).value();
    REQUIRE(page.size() == 1);
    CHECK(page.front().name == "[1]");
    CHECK(page.front().type == "str");
    CHECK(page.front().text == R"("b")");
    CHECK(page.front().parts == NoVariables);
    CHECK(session.variables(locals, 1, 5).value().empty());
    CHECK(session.variables(NoVariables, 0, 1).error() == Refusal::NoSuchVariables);

    CHECK(debugged.go(ResumeKind::StepOut) == 8);
    // New ones have other numbers, so that nobody gets another value than the one asked for.
    REQUIRE(session.scopes(0).has_value());
    CHECK(session.variables(locals, 0, 1).error() == Refusal::NoSuchVariables);
    CHECK(session.variables(names, 0, 1).error() == Refusal::NoSuchVariables);

    REQUIRE(session.resume(ResumeKind::Continue).has_value());
    CHECK_FALSE(debugged.events().nextStop());
    CHECK(session.variables(names, 0, 1).error() == Refusal::NotStopped);
    CHECK(debugged.events().end() == ProgramEnd {});
}

TEST_CASE("Debugger.a_deep_recursion_runs_as_without_a_debugger")
{
    auto debugged = Debugged { "uses console\n"
                               "let rec sum (n: i64): i64 =\n"
                               "    if n == 0 then 0\n"
                               "    else n + sum (n - 1)\n"
                               "println (sum 9000)\n" };
    REQUIRE(debugged.session().start().has_value());
    CHECK(!debugged.events().nextStop());
    CHECK(debugged.events().end().value().message.empty());
    CHECK(debugged.events().output() == "40504500\n");
}

// ---- Pause and end

TEST_CASE("Debugger.pauses_a_program_and_ends_it")
{
    auto debugged = Debugged { "uses console, diverge\n"
                               "try\n"
                               "    println \"runs\"\n"
                               "    let mut n = 0\n"
                               "    while true do\n"
                               "        n <- n + 1\n"
                               "finally\n"
                               "    println \"cleanup\"\n" };
    REQUIRE(debugged.session().start().has_value());
    debugged.events().waitForOutput("runs");
    debugged.session().pause();
    CHECK(debugged.events().nextStop() == Stop { .reason = StopReason::Pause, .breakpoint = {} });
    auto const line = debugged.line();
    CHECK((line >= 4 && line <= 6));

    auto const isStopped = GENERATE(true, false);
    if (!isStopped)
        REQUIRE(debugged.session().resume(ResumeKind::Continue).has_value());
    debugged.session().terminate();
    CHECK(!debugged.events().nextStop());
    CHECK(debugged.events().output() == "runs\ncleanup\n");
    CHECK(debugged.events().end()->exitCode == 130);
    CHECK(debugged.session().resume(ResumeKind::Continue) == std::unexpected { Refusal::NotStopped });
    CHECK(debugged.session().start() == std::unexpected { Refusal::AlreadyStarted });
}

TEST_CASE("Debugger.a_stopped_program_that_is_to_end_runs_only_its_cleanup")
{
    struct Row
    {
        std::string_view what;
        std::string source;            ///< Stops at the line with `# here`.
        std::vector<ResumeKind> steps; ///< How it goes on from there, before it is to end.
        std::string output;
    };

    auto const row = GENERATE(values<Row>({
        { .what = "nothing on the way counts for Ctrl-C",
          .source = "uses console\n"
                    "try\n"
                    "    println \"one\"\n"
                    "    println \"two\" # here\n"
                    "    println \"three\"\n"
                    "finally\n"
                    "    println \"cleanup\"\n",
          .output = "one\ncleanup\n" },
        { .what = "after a step",
          .source = "uses console\n"
                    "println \"one\" # here\n"
                    "println \"two\"\n"
                    "println \"three\"\n",
          .steps = { ResumeKind::StepOver },
          .output = "one\n" },
        { .what = "a loop, which keeps the count in a local",
          .source = "uses console\n"
                    "let mut sum = 0\n"
                    "for n in 1..3 do\n"
                    "    sum <- sum + n # here\n"
                    "    println sum\n"
                    "println \"end\"\n",
          .output = "" },
        { .what = "a second turn of a loop",
          .source = "uses console\n"
                    "for n in [1; 2; 3] do\n"
                    "    println n # here\n",
          .steps = { ResumeKind::Continue },
          .output = "1\n" },
        { .what = "a native function has called it",
          .source = "uses console, clock\n"
                    "let needed = time (fun () ->\n"
                    "    println \"in\" # here\n"
                    "    println \"on\")\n"
                    "println \"after\"\n",
          .output = "" },
        { .what = "the library has called it, and nothing else is on its line",
          .source = "uses console\n"
                    "let twice (n: i64): i64 =\n"
                    "    n * 2 # here\n"
                    "[1; 2] |> map twice |> each println\n",
          .output = "" },
        { .what = "the rest of a line after a step out",
          .source = "uses console\n"
                    "let twice (n: i64): i64 =\n"
                    "    n * 2 # here\n"
                    "println (twice 4)\n",
          .steps = { ResumeKind::StepOut },
          .output = "" },
        { .what = "a function that ends right behind a step out, for a native function",
          .source = "uses console, clock\n"
                    "let twice (n: i64): i64 =\n"
                    "    n * 2 # here\n"
                    "let needed = time (fun () -> twice 4 + 1)\n"
                    "println \"after\"\n",
          .steps = { ResumeKind::StepOut },
          .output = "" },
        { .what = "code that calls nothing, which the cleanup would show",
          .source = "uses console\n"
                    "let mut n = 1\n"
                    "try\n"
                    "    n <- 2 # here\n"
                    "    n <- 3\n"
                    "finally\n"
                    "    println n\n",
          .output = "1\n" },
        { .what = "a check that would fail",
          .source = "let xs = [1] # here\nlet none = xs[7]\n",
          .output = "" },
        { .what = "the last line",
          .source = "uses console\nprintln \"one\"\nlet last = 1 + 2 # here\n",
          .output = "one\n" },
        { .what = "a cleanup, which goes on to its end",
          .source = "uses console\n"
                    "try\n"
                    "    println \"one\"\n"
                    "finally\n"
                    "    println \"cleanup\" # here\n"
                    "    println \"goes on\"\n"
                    "println \"after\"\n",
          .output = "one\ncleanup\ngoes on\n" },
    }));
    INFO(row.what);
    auto const before = std::string_view { row.source }.substr(0, row.source.find("# here"));
    auto debugged = Debugged { row.source };
    auto const line = static_cast<uint32_t>(std::ranges::count(before, '\n')) + 1;
    REQUIRE(debugged.breakAt({ line }) == Lines { line });
    REQUIRE(debugged.session().start().has_value());
    REQUIRE(debugged.events().nextStop());
    for (auto const step: row.steps)
        REQUIRE(debugged.go(step));

    debugged.session().terminate();
    CHECK(!debugged.events().nextStop());
    CHECK(debugged.events().output() == row.output);
    CHECK(debugged.events().end() == ProgramEnd { .exitCode = 130, .message = {} });
}

TEST_CASE("Debugger.the_end_of_the_session_ends_the_program")
{
    // What the program does when its user leaves, and what it prints first.
    auto const [body, firstOutput] = GENERATE(table<std::string, std::string>({
        { "let mut n = 0\nwhile true do\n    n <- n + 1\n", "runs" },
        { std::format("& \"{}\" ready-wait 60000\n", testProgram()), "ready" },
        { std::format("& \"{}\" endless\n", testProgram()), "y" },
        { std::format("try\n    & \"{0}\" ready-wait 60000\nfinally\n"
                      "    match (& \"{0}\" wait 60000) with\n    | Ok _ -> ()\n    | Error _ -> ()\n",
                      testProgram()),
          "ready" },
    }));
    INFO(body);
    auto world = World { "uses console, diverge, process\nprintln \"runs\"\n" + body };
    auto const begin = std::chrono::steady_clock::now();
    REQUIRE(world.launch().has_value());
    CHECK(world.events.ends() == 0);
    {
        auto const session = world.launch();
        REQUIRE(session.has_value());
        REQUIRE((*session)->start().has_value());
        world.events.waitForOutput(firstOutput);
    }
    CHECK(world.events.ends() == 1);
    CHECK(std::chrono::steady_clock::now() - begin < 30s);
}

TEST_CASE("Debugger.a_running_program_ends_at_its_next_line")
{
    auto debugged = Debugged { "uses console\nprintln \"one\"\nprintln \"two\"\nprintln \"three\"\n" };
    debugged.events().holdOutput(Hold::Yes);
    REQUIRE(debugged.session().start().has_value());
    // The program is within its first line until the output goes on.
    debugged.events().waitForOutput("one");
    debugged.session().terminate();
    debugged.events().holdOutput(Hold::No);
    CHECK(!debugged.events().nextStop());
    CHECK(debugged.events().output() == "one\n");
    CHECK(debugged.events().end() == ProgramEnd { .exitCode = 130, .message = {} });
}

TEST_CASE("Debugger.nothing_more_runs_once_the_session_of_a_stopped_program_ends")
{
    auto world = World { "uses console\nprintln \"one\"\nprintln \"two\"\nprintln \"three\"\n" };
    {
        auto const session = world.launch();
        REQUIRE(session.has_value());
        std::ignore = (*session)->setBreakpoints(File, Lines { 3 });
        REQUIRE((*session)->start().has_value());
        REQUIRE(world.events.nextStop());
    }
    CHECK(world.events.output() == "one\n");
    CHECK(world.events.end() == ProgramEnd { .exitCode = 130, .message = {} });
}

TEST_CASE("Debugger.the_second_wish_to_end_also_ends_the_cleanup")
{
    auto debugged = Debugged { "uses console, diverge\n"
                               "try\n"
                               "    println \"runs\"\n"
                               "    while true do ()\n"
                               "finally\n"
                               "    println \"cleanup\"\n"
                               "    while true do ()\n" };
    REQUIRE(debugged.session().start().has_value());
    debugged.events().waitForOutput("runs");
    debugged.session().terminate();
    debugged.events().waitForOutput("cleanup");
    CHECK(!debugged.events().end());
    debugged.session().terminate();
    CHECK(!debugged.events().nextStop());
}

TEST_CASE("Debugger.a_command_gets_the_users_wish_to_end")
{
    auto debugged = Debugged { std::format("uses console, process\n"
                                           "try\n"
                                           "    & \"{}\" ready-wait 60000\n"
                                           "finally\n"
                                           "    println \"cleanup\"\n",
                                           testProgram()) };
    REQUIRE(debugged.session().start().has_value());
    debugged.events().waitForOutput("ready");
    debugged.session().terminate();
    CHECK(!debugged.events().nextStop());
    CHECK(debugged.events().output() == "ready\ncleanup\n");
    CHECK(debugged.events().end().value().exitCode == 130);
}

TEST_CASE("Debugger.tells_how_a_program_failed")
{
    auto debugged = Debugged { "uses console\nlet head (xs: list<i64>): i64 = xs[0]\nprintln (head [])\n" };
    REQUIRE(debugged.session().start().has_value());
    CHECK(!debugged.events().nextStop());
    auto const end = debugged.events().end();
    REQUIRE(end.has_value());
    CHECK(end->exitCode == 1);
    INFO(end->message);
    CHECK(end->message.starts_with(std::format("{}:2:", File)));
}

TEST_CASE("Debugger.a_failure_in_a_chain_is_at_its_stage")
{
    auto debugged = Debugged { std::string { "uses console\n"
                                             "let big = 300\n"
                                             "let small =\n"
                                             "    big\n"
                                             "    |> u8\n"
                                             "println small\n" },
                               StopAtStart::Yes };
    CHECK(debugged.walk(ResumeKind::StepOver) == Lines { 2, 4, 5 });
    CHECK(debugged.events().end()
          == ProgramEnd {
              .exitCode = 1,
              .message = std::format("{}:5:8: check failed: the number does not fit the new type", File) });
}

TEST_CASE("Debugger.a_program_with_mistakes_is_refused")
{
    auto world = World { "let x: i64 = \"text\"\n" };
    for (auto const file: { File, OtherFile })
    {
        auto const launched = world.launch(file);
        REQUIRE(!launched.has_value());
        INFO(launched.error().front());
        CHECK(launched.error().front().starts_with(file));
    }
    CHECK(world.events.ends() == 0);
}

#if !defined(_WIN32)
TEST_CASE("Debugger.what_a_command_leaves_behind_does_not_hold_up_the_end")
{
    // The shell ends at once, and what it started goes on. It ends by itself: the first soon after nobody
    // reads its output any more, the second after its time.
    auto const left = GENERATE(as<std::string> {}, "endless", "wait 3000");
    INFO(left);
    auto debugged = Debugged { std::format("uses console, process\n"
                                           "& sh -c \"'{}' {} &\"\n"
                                           "println \"after\"\n",
                                           testProgram(),
                                           left) };
    debugged.breakAt({ 3 });
    auto const begin = std::chrono::steady_clock::now();
    REQUIRE(debugged.session().start().has_value());
    REQUIRE(debugged.events().nextStop());
    CHECK(!debugged.go(ResumeKind::Continue));
    CHECK(std::chrono::steady_clock::now() - begin < 30s);
    CHECK(debugged.events().output().contains("after\n"));
    CHECK(debugged.events().ends() == 1);
}
#endif

// ---- Output

TEST_CASE("Debugger.tells_what_commands_print_in_the_order_of_the_program")
{
    auto debugged = Debugged { std::format("uses console, process\n"
                                           "println \"one\"\n"
                                           "& \"{0}\" both\n"
                                           "println \"three\"\n"
                                           "& \"{0}\" copy\n"
                                           "println \"four\"\n",
                                           testProgram()) };
    debugged.breakAt({ 4 });
    REQUIRE(debugged.session().start().has_value());
    REQUIRE(debugged.events().nextStop());
    CHECK(debugged.events().output() == "one\noutput\n");
    CHECK(debugged.events().errors() == "errors\n");
    CHECK(!debugged.go(ResumeKind::Continue));
    // The second command found the end of its input.
    CHECK(debugged.events().output() == "one\noutput\nthree\nfour\n");
}
