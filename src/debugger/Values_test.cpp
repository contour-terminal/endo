// SPDX-License-Identifier: Apache-2.0
#include <core/platform/testing/InMemoryFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <format>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <codegen/DebugTables.hpp>
#include <debugger/Values.hpp>
#include <frontend/check/Modules.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/debug/Debugger.hpp>
#include <program/EmbeddedLibrary.hpp>
#include <program/Program.hpp>
#include <runtime/Session.hpp>
#include <runtime/SharedModule.hpp>
#include <runtime/TestLibrary.hpp>

using namespace endo;
using namespace endo::debugger;
namespace api = isoline::api;
namespace debug = isoline::debug;

namespace
{

using Texts = std::vector<std::string>;

/// Keeps what a program prints. Somebody presses Ctrl-C if a test says so.
class KeepingHost final: public runtime::Host
{
  public:
    [[nodiscard]] platform::WriteResult write(runtime::Stream /*stream*/,
                                              std::string_view text) noexcept override
    {
        output += text;
        return platform::WriteResult::Complete;
    }

    [[nodiscard]] platform::WriteResult flush() noexcept override { return platform::WriteResult::Complete; }

    [[nodiscard]] runtime::CtrlC takeInterrupt() noexcept override
    {
        return std::exchange(isPressed, false) ? runtime::CtrlC::Pressed : runtime::CtrlC::NotPressed;
    }

    std::string output;
    bool isPressed = false;
};

/// What a test does with a stopped program.
using AtStop = std::function<void(
    Values& values, uint32_t instance, codegen::DebugTables const& tables, codegen::SourcePlace place)>;

/// Runs a program and stops it at the first instruction of a line, each time it gets there.
class StoppedProgram final: private debug::IDebugHandler
{
  public:
    /// @param source The program.
    /// @param line The line.
    /// @param atStop Looks at it.
    /// @param host Gets what it prints; its own if there is none.
    StoppedProgram(std::string source, uint32_t line, AtStop atStop, KeepingHost* host = nullptr):
        _atStop { std::move(atStop) }
    {
        auto files = core::platform::testing::InMemoryFileSystem {};
        auto modules = frontend::FileModuleSource { files, {} };
        auto program =
            program::compile("/test.endo", std::move(source), modules, program::EmbeddedLibrary::instance());
        INFO((program ? std::string {} : program::toLine(program.error().diagnostics.front())));
        REQUIRE(program.has_value());
        REQUIRE(program->modules.size() == 1);
        _module = std::make_shared<runtime::SharedModule>(std::move(program->modules.front()));
        setBreakpoints(line);

        auto system = runtime::testing::TestLibrary {};
        auto options = runtime::SessionOptions {};
        options.library = &system.library;
        options.debugger = &_debugger;
        _session = runtime::Session::create(options, host != nullptr ? *host : _host).value();
        _access = _session->debugAccess();
        auto linked =
            program::Program { .library = std::move(program->library), .modules = {}, .warnings = {} };
        linked.library.push_back(_module);
        auto const ending = program::run(*_session, std::move(linked));
        INFO((ending ? std::string {} : ending.error()));
        REQUIRE(ending.has_value());
        exitCode = program::exitOf(*ending, "test.endo").code;
    }

    int stops = 0;
    int exitCode = -1;

  private:
    void setBreakpoints(uint32_t line)
    {
        auto const loaded = _module->loaded(api::ExecutionEngine::Interpreter, api::DebugCode::Emitted);
        REQUIRE(loaded.has_value());
        _map = debug::CodeMap::of(*loaded).value();
        auto seen = std::map<uint32_t, uint32_t> {};
        for (auto const& position: _module->compiled().positions)
            if (position.range.line == line
                && seen.try_emplace(position.function, position.instruction).second)
                REQUIRE(_debugger
                            .setBreakpoint(*loaded,
                                           _map->locationOf(position.function, position.instruction).value())
                            .has_value());
        REQUIRE_FALSE(seen.empty());
    }

    [[nodiscard]] debug::Resume onStop(debug::PausedGuest& guest) override
    {
        ++stops;
        auto const& frame = guest.frames().front();
        auto const instruction = _map->ordinalOf(frame.location).value();
        auto const& positions = _module->compiled().positions;
        auto const position = std::ranges::find_if(positions, [&](codegen::SourcePosition const& each) {
            return each.function == frame.location.function && each.instruction == instruction;
        });
        REQUIRE(position != positions.end());
        auto values = Values { guest, *_access };
        _atStop(values,
                frame.instance,
                _module->compiled().debug,
                { .line = position->range.line, .column = position->range.column });
        return {};
    }

    KeepingHost _host;
    AtStop _atStop;
    debug::Debugger _debugger { *this };
    std::shared_ptr<runtime::SharedModule> _module;
    std::optional<debug::CodeMap> _map;
    std::optional<runtime::DebugAccess> _access;
    std::optional<runtime::Session> _session;
};

Texts textsOf(std::vector<ShownValue> const& values)
{
    return values | std::views::transform([](ShownValue const& value) {
               return std::format("{}: {} = {}", value.name, value.type, value.text);
           })
           | std::ranges::to<std::vector>();
}

/// @return The variables of the innermost function at the last stop at a line.
Texts variablesAt(std::string const& source, uint32_t line)
{
    auto shown = Texts {};
    auto const program =
        StoppedProgram { source,
                         line,
                         [&](Values& values, uint32_t, auto const& tables, codegen::SourcePlace place) {
                             shown = textsOf(values.variables(0, tables, place));
                         } };
    CHECK(program.stops > 0);
    CHECK(program.exitCode == 0);
    return shown;
}

/// @param expression A value.
/// @return How a debugger shows it, as "type = text".
std::string shownAs(std::string const& expression, std::string const& before = {})
{
    auto const source =
        std::format("uses console\n{}\nlet f () =\n    let x = {}\n    println \"\"\n\nf ()\n",
                    before.empty() ? "type Unused = {{ a: i64 }}" : before,
                    expression);
    auto const lines = static_cast<uint32_t>(std::ranges::count(source, '\n'));
    auto const shown = variablesAt(source, lines - 2);
    REQUIRE(shown.size() == 1);
    return shown.front().substr(std::string_view { "x: " }.size());
}

} // namespace

TEST_CASE("Values.text")
{
    struct Row
    {
        std::string expression;
        std::string shown;
    };

    for (auto const& row: std::vector<Row> {
             { .expression = "5", .shown = "i64 = 5" },
             { .expression = "-5", .shown = "i64 = -5" },
             { .expression = "9223372036854775807", .shown = "i64 = 9223372036854775807" },
             { .expression = "u8 200", .shown = "u8 = 200" },
             { .expression = "i8 (-3)", .shown = "i8 = -3" },
             { .expression = "true", .shown = "bool = true" },
             { .expression = "2.5", .shown = "f64 = 2.5" },
             { .expression = "()", .shown = "unit = ()" },
             { .expression = R"("a\n\"b\"")", .shown = R"(str = "a\n\"b\"")" },
             { .expression = R"("süß")", .shown = R"(str = "süß")" },
             { .expression = "[1; 2; 3]", .shown = "list<i64> = [1; 2; 3]" },
             { .expression = R"([["a"]; []])", .shown = R"(list<list<str>> = [["a"]; []])" },
             { .expression = "(1, \"a\", true)", .shown = "(i64, str, bool) = (1, \"a\", true)" },
             { .expression = "Some 5", .shown = "option<i64> = Some 5" },
             { .expression = "ref [1]", .shown = "ref<list<i64>> = ref [1]" },
             { .expression = "fun (n: i64) -> n + 1", .shown = "i64 -> i64 = <function>" },
             { .expression = "lazy (1 / 0)", .shown = "lazy<i64> = <lazy>" },
         })
    {
        INFO(row.expression);
        CHECK(shownAs(row.expression) == row.shown);
    }
}

TEST_CASE("Values.text_of_declared_types")
{
    auto const types = std::string { "type P = { x: i64; name: str }\ntype S =\n    | Dot\n"
                                     "    | Rect of width: f64 * height: f64\n    | At of P" };
    CHECK(shownAs("{ x = 1; name = \"a\" }", types) == R"(P = { x = 1; name = "a" })");
    CHECK(shownAs("Dot", types) == "S = Dot");
    CHECK(shownAs("Rect (1.5, 2.0)", types).starts_with("S = Rect (1.5, 2"));
    CHECK(shownAs("[At { x = 1; name = \"\" }]", types) == R"(list<S> = [At { x = 1; name = "" }])");
}

TEST_CASE("Values.long_values_are_cut")
{
    // As many elements as would take seconds to write.
    auto const list = shownAs("List.init 300000 (fun n -> n)");
    CHECK(list.starts_with("list<i64> = [0; 1; 2; "));
    CHECK(list.ends_with("…"));
    CHECK(list.size() < 250);
    auto const text = shownAs("String.replicate 100000 \"ä\"");
    CHECK(text.starts_with("str = \"ää"));
    CHECK(text.ends_with("ä…"));
}

TEST_CASE("Values.variables")
{
    auto const source = std::string { R"(uses console

let total (numbers: list<i64>) (start: i64): i64 =
    let mut sum = start
    for n in numbers do
        sum <- sum + n
    let sum = $"sum {sum}"
    println sum
    7

let pair (a: 'a) (b: 'b): ('b, 'a) =
    (b, a)

println (total [3; 4] 10)
println (pair 1 "x")
each (fun (n: i64) ->
    println n) [8; 9]
)" };
    CHECK(variablesAt(source, 4) == Texts { "numbers: list<i64> = [3; 4]", "start: i64 = 10" });
    CHECK(variablesAt(source, 6)
          == Texts { "numbers: list<i64> = [3; 4]", "start: i64 = 10", "sum: i64 = 13", "n: i64 = 4" });
    // The second one hides the first.
    CHECK(variablesAt(source, 8)
          == Texts { "numbers: list<i64> = [3; 4]", "start: i64 = 10", "sum: str = \"sum 17\"" });
    CHECK(variablesAt(source, 12) == Texts { "a: 'a = 1", "b: 'b = \"x\"" });
    CHECK(variablesAt(source, 17) == Texts { "n: i64 = 9" });
}

TEST_CASE("Values.captured_variables")
{
    auto const source = std::string { R"(uses console

let count (step: i64): unit =
    let seen = ref 0
    let mut last = 0
    each (fun (n: i64) ->
        seen.value <- seen.value + step
        println n) [1; 2; 3]
    last <- seen.value
    println last

count 5
)" };
    CHECK(variablesAt(source, 8) == Texts { "n: i64 = 3", "step: i64 = 5", "seen: ref<i64> = ref 15" });
}

TEST_CASE("Values.top_level_values")
{
    auto shown = std::map<uint32_t, Texts> {};
    auto const source = std::string { R"(uses console

let first = 1
let names = ["a"]
println first
let later = 2
println later
)" };
    for (auto const line: { 3U, 5U, 7U })
        std::ignore = StoppedProgram {
            source,
            line,
            [&](Values& values, uint32_t instance, auto const& tables, codegen::SourcePlace place) {
                shown[line] = textsOf(values.topLevelValues(instance, tables, place));
            }
        };
    // What has no value yet is not there, instead of a 0 that nobody has written.
    CHECK(shown[3].empty());
    CHECK(shown[5] == Texts { "first: i64 = 1", "names: list<str> = [\"a\"]" });
    CHECK(shown[7] == Texts { "first: i64 = 1", "names: list<str> = [\"a\"]", "later: i64 = 2" });
}

TEST_CASE("Values.parts")
{
    auto shown = std::map<std::string, Texts> {};
    auto const source = std::string { R"(uses console

type P = { x: i64; names: list<str> }
type S = Rect of width: f64 * f64

let f () =
    let list = [(1, "a"); (2, "b"); (3, "c")]
    let record = { x = 5; names = ["n"] }
    let case = Rect (1.5, 2.5)
    let some = Some [1]
    let cell = ref 7
    let many = List.init 5000 (fun n -> n)
    let number = 5
    println ""

f ()
)" };
    auto const program =
        StoppedProgram { source,
                         14,
                         [&](Values& values, uint32_t, auto const& tables, codegen::SourcePlace place) {
                             for (auto const& variable: values.variables(0, tables, place))
                             {
                                 if (!variable.parts)
                                     continue;
                                 auto const parts = values.parts(*variable.parts, 0, UINT32_MAX);
                                 shown[variable.name] = textsOf(parts);
                                 if (variable.name == "list")
                                 {
                                     shown["page"] = textsOf(values.parts(*variable.parts, 1, 1));
                                     shown["inner"] = textsOf(values.parts(*parts.at(2).parts, 0, 10));
                                 }
                             }
                         } };
    CHECK(shown.at("list")
          == Texts { R"([0]: (i64, str) = (1, "a"))",
                     R"([1]: (i64, str) = (2, "b"))",
                     R"([2]: (i64, str) = (3, "c"))" });
    CHECK(shown.at("page") == Texts { R"([1]: (i64, str) = (2, "b"))" });
    CHECK(shown.at("inner") == Texts { "0: i64 = 3", R"(1: str = "c")" });
    CHECK(shown.at("record") == Texts { "x:  = 5", R"(names:  = ["n"])" });
    CHECK(shown.at("case") == Texts { "width:  = 1.5", "1:  = 2.5" });
    CHECK(shown.at("some") == Texts { "0: list<i64> = [1]" });
    CHECK(shown.at("cell") == Texts { "value: i64 = 7" });
    CHECK(shown.at("many").size() == MaxParts);
    CHECK_FALSE(shown.contains("number"));
}

TEST_CASE("Values.looking_changes_nothing")
{
    // Whoever asks the program to end is not overheard, however much is looked at.
    auto const source = std::string { R"(uses console

let mut n = 0
while true do
    n <- n + 1
)" };
    auto host = KeepingHost {};
    auto stops = 0;
    auto const program = StoppedProgram {
        source,
        5,
        [&](Values& values, uint32_t instance, auto const& tables, codegen::SourcePlace place) {
            host.isPressed = ++stops == 3;
            for ([[maybe_unused]] auto const again: std::views::iota(0, 2000))
                std::ignore = values.topLevelValues(instance, tables, place);
            CHECK(host.isPressed == (stops == 3));
        },
        &host
    };
    CHECK(program.exitCode == 130);
}
