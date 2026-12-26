// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include <debugger/Expressions.hpp>
#include <debugger/TestDebugger.hpp>

using namespace endo::debugger;
using namespace endo::debugger::testing;
using namespace std::chrono_literals;
using Catch::Matchers::ContainsSubstring;

namespace
{
/// The line of a program that has `# here`.
uint32_t lineOf(std::string_view source, std::string_view mark = "# here")
{
    auto const before = source.substr(0, source.find(mark));
    return static_cast<uint32_t>(std::ranges::count(before, '\n')) + 1;
}

/// Starts a program that stops at `# here`.
void startAndStop(Debugged& debugged, std::string_view source)
{
    REQUIRE(debugged.breakAt({ lineOf(source) }) == Lines { lineOf(source) });
    REQUIRE(debugged.session().start().has_value());
    REQUIRE(debugged.events().nextStop());
}

/// What the user reads: `value: type`, or `!` and the reason why there is none.
std::string answerTo(Debugged& debugged, std::string_view expression, uint32_t frame = 0)
{
    auto const value = debugged.session().evaluate(frame, expression);
    return value ? value->text + ": " + value->type : "!" + value.error();
}

/// Sets one breakpoint.
Breakpoint set(Debugged& debugged, WantedBreakpoint const& wanted)
{
    auto const answers = debugged.session().setBreakpoints(File, std::vector { wanted });
    REQUIRE(answers.size() == 1);
    return answers.front();
}

constexpr auto Program = std::string_view { R"(uses console, state

type Point = { x: i64; y: i64; name: str }
type Shape =
    | Circle of radius: f64
    | Named of str * list<i64>

let factor = 10
let mut total = 1
let scale (n: i64): i64 = n * factor
let greet (n: i64) = println n
let readTotal () = total
let private hidden (p: Point): i64 = p.x + p.y
let rec down (n: i64): i64 = if n <= 0 then 0 else down (n - 1)
let rec deep (n: i64): i64 = if n <= 0 then 0 else 1 + deep (n - 1)
let head2 (xs: list<i64>): i64 = xs[0]

let work (point: Point) (names: list<str>) (action: i64 -> unit) =
    let inner = point.x + 1
    let small: u8 = 5
    let ratio = 0.5
    let flag = true
    let box = ref 3
    let later = lazy (inner * 2)
    let shape = Circle 2.0
    let maybe = Some "a"
    let nothing = ()
    action inner # here
    println (force later)
    let after = 7
    println after

total <- 2
let origin = { x = 3; y = 4; name = "o" }
work origin ["a"; "bc"] greet
let unsetYet = 12
println (scale unsetYet)
println (hidden origin)
)" };
} // namespace

TEST_CASE("Expressions.answers")
{
    auto debugged = Debugged { std::string { Program } };
    startAndStop(debugged, Program);

    struct Row
    {
        std::string_view expression;
        std::string_view answer;
    };

    for (auto const& row: std::vector<Row> {
             // Names, fields, operators and constants.
             { .expression = "inner", .answer = "4: i64" },
             { .expression = " inner ", .answer = "4: i64" },
             { .expression = "point.name", .answer = R"("o": str)" },
             { .expression = "inner + 1 * 2", .answer = "6: i64" },
             { .expression = "small + 1", .answer = "6: u8" },
             { .expression = "ratio * 3.0", .answer = "1.5: f64" },
             { .expression = "flag && inner > 3", .answer = "true: bool" },
             { .expression = "names[1]", .answer = R"("bc": str)" },
             { .expression = R"($"{point.name}-{inner}")", .answer = R"("o-4": str)" },
             { .expression = "inner # a comment", .answer = "4: i64" },
             { .expression = "nothing", .answer = "(): unit" },
             { .expression = "(nothing, inner)", .answer = "((), 4): (unit, i64)" },
             { .expression = "let twice = inner * 2\ntwice + 1", .answer = "9: i64" },
             { .expression = "let mut sum = 0\nfor n in [1; inner] do\n    sum <- sum + n\nsum",
               .answer = "5: i64" },
             { .expression = "(& echo a)", .answer = "Ok \"a\": result<str, Error>" },
             // Functions of the library, also those that the program does not use, and of the file.
             { .expression = "length names", .answer = "2: i64" },
             { .expression = "names |> map (fun name -> length (split \"\" name)) |> length",
               .answer = "2: i64" },
             { .expression = "scale inner", .answer = "40: i64" },
             { .expression = "hidden point", .answer = "7: i64" },
             { .expression = "[1; 2; 3] |> filter (_ > inner - 3) |> sort", .answer = "[2; 3]: list<i64>" },
             // The types of the file.
             { .expression = "{ x = inner; y = 0; name = \"n\" }",
               .answer = R"({ x = 4; y = 0; name = "n" }: Point)" },
             { .expression = "match shape with\n| Circle r -> r\n| Named _ -> 0.0", .answer = "2.0: f64" },
             { .expression = "shape == Circle 2.0", .answer = "true: bool" },
             { .expression = "maybe ?| \"none\"", .answer = R"("a": str)" },
             // Top-level values, also one that changes.
             { .expression = "factor + 1", .answer = "11: i64" },
             { .expression = "total", .answer = "2: i64" },
             { .expression = "total + 1", .answer = "3: i64" },
             { .expression = "origin.y + 1", .answer = "5: i64" },
             // What has a `ref` can be looked at.
             { .expression = "box", .answer = "ref 3: ref<i64>" },
             { .expression = "box.value", .answer = "3: i64" },
             { .expression = "action", .answer = "<function>: i64 -> unit" },
         })
    {
        INFO(row.expression);
        CHECK(answerTo(debugged, row.expression) == row.answer);
    }
    // Each frame has its own names.
    CHECK(answerTo(debugged, "origin.x + 1", 1) == "4: i64");
    CHECK_THAT(answerTo(debugged, "inner + 1", 1), ContainsSubstring("unknown name 'inner'"));
    CHECK(answerTo(debugged, "1", 2) == "!there is no such frame");

    auto const list = debugged.session().evaluate(0, "names |> map toUpper");
    REQUIRE(list.has_value());
    auto const parts = debugged.session().variables(list->parts, 0, 10);
    REQUIRE(parts.has_value());
    REQUIRE(parts->size() == 2);
    CHECK(parts->back().text == R"("BC")");
    CHECK(parts->back().type == "str");
}

TEST_CASE("Expressions.what_is_refused")
{
    auto debugged = Debugged { std::string { Program } };
    startAndStop(debugged, Program);

    struct Row
    {
        std::string_view expression;
        std::string_view reason;
    };

    for (auto const& row: std::vector<Row> {
             { .expression = "", .reason = "there is no expression" },
             { .expression = "inner +", .reason = "" },
             { .expression = "1) + (2", .reason = "" },
             { .expression = "inner + ratio", .reason = "" },
             { .expression = "missing", .reason = "unknown name 'missing'" },
             // Whatever could change something, print or not end.
             { .expression = "println inner", .reason = "the expression uses console" },
             { .expression = "greet 1", .reason = "the expression uses console" },
             { .expression = "total <- 5", .reason = "" },
             { .expression = "box.value <- 5", .reason = "the expression uses state" },
             { .expression = "readTotal ()", .reason = "the expression uses state" },
             { .expression = "File.readAll \"a\"", .reason = "the expression uses fs.read" },
             { .expression = "(& git status)", .reason = "the expression uses" },
             { .expression = "while true do ()", .reason = "" },
             // Its type does not say that it prints.
             { .expression = "action 1", .reason = "nobody knows here what that does" },
             { .expression = "[1] |> each action", .reason = "nobody knows here what that does" },
             // Not there yet, also if only a function uses it.
             { .expression = "unsetYet + 1", .reason = "'unsetYet' has no value yet" },
             { .expression = "after", .reason = "unknown name 'after'" },
             // Failures are answers.
             { .expression = "names[9]", .reason = "check failed: " },
             { .expression = "head2 []", .reason = "check failed: " },
             { .expression = "inner / 0", .reason = "check failed: " },
             { .expression = "deep 100000000", .reason = "" },
             { .expression = "down 9000000000", .reason = "it takes too long" },
         })
    {
        INFO(row.expression);
        auto const answer = answerTo(debugged, row.expression);
        INFO(answer);
        CHECK(answer.starts_with("!"));
        CHECK_THAT(answer, ContainsSubstring(std::string { row.reason }));
        CHECK(!answer.contains("debuggedExpression"));
    }
    // The program has not noticed anything.
    auto const before = debugged.events().errors();
    CHECK(answerTo(debugged, "inner + total") == "6: i64");
    debugged.breakAt({});
    CHECK(!debugged.go(ResumeKind::Continue));
    CHECK(debugged.events().output() == "4\n8\n7\n120\n7\n");
    CHECK(debugged.events().errors() == before);
    CHECK(debugged.events().end() == ProgramEnd {});
}

TEST_CASE("Expressions.the_program_does_not_notice")
{
    // The value of a `lazy` that is asked for is computed by the program itself later, with its stops. Nor
    // does an evaluation that is cut off within a cleanup or a `lazy` leave anything behind.
    auto const source = std::string { "uses console\n"                                                    // 1
                                      "let rec slow (n: i64): i64 = if n <= 0 then 1 else slow (n - 1)\n" // 2
                                      "let guarded (n: i64): i64 =\n"                                     // 3
                                      "    try\n"                                                         // 4
                                      "        n\n"                                                       // 5
                                      "    finally\n"                                                     // 6
                                      "        ignore (slow 9000000000)\n"                                // 7
                                      "let value = lazy {\n"                                              // 8
                                      "    let part = 20\n"                                               // 9
                                      "    part + 1\n"                         // 10
                                      "}\n"                                    // 11
                                      "let endless = lazy (slow 9000000000)\n" // 12
                                      "try\n"                                  // 13
                                      "    println \"body\"\n"                 // 14
                                      "finally\n"                              // 15
                                      "    println \"cleanup\"\n"              // 16
                                      "println (force value)\n"                // 17
                                      "println \"end\"\n" };                   // 18
    auto debugged = Debugged { source };
    // Before the cleanup, within it, and behind it.
    debugged.breakAt({ 14, 16, 17, 9 });
    REQUIRE(debugged.session().start().has_value());
    for (auto const line: { 14U, 16U, 17U })
    {
        REQUIRE(debugged.events().nextStop());
        REQUIRE(debugged.line() == line);
        CHECK(answerTo(debugged, "force value + 1") == "22: i64");
        CHECK(answerTo(debugged, "guarded 1") == "!it takes too long");
        CHECK(answerTo(debugged, "force endless") == "!it takes too long");
        REQUIRE(debugged.session().resume(ResumeKind::Continue).has_value());
    }
    REQUIRE(debugged.events().nextStop());
    CHECK(debugged.line() == 9);
    // Of a value that is being computed, too.
    CHECK(answerTo(debugged, "force value") == "21: i64");

    auto const isEnded = GENERATE(false, true);
    if (isEnded)
        debugged.session().terminate();
    else
        REQUIRE(debugged.session().resume(ResumeKind::Continue).has_value());
    CHECK(!debugged.events().nextStop());
    CHECK(debugged.events().output() == (isEnded ? "body\ncleanup\n" : "body\ncleanup\n21\nend\n"));
    CHECK(debugged.events().end()->exitCode == (isEnded ? 130 : 0));
}

TEST_CASE("Expressions.the_time_is_limited_too")
{
    auto const source = std::string { "uses console\n"
                                      "let rec slow (n: i64): i64 = if n <= 0 then 1 else slow (n - 1)\n"
                                      "let guarded (n: i64): i64 =\n"
                                      "    try\n"
                                      "        slow n\n"
                                      "    finally\n"
                                      "        ignore (slow n)\n"
                                      "println \"one\"\n"
                                      "println \"end\" # here\n" };
    auto debugged = Debugged { source, StopAtStart::No, UINT64_MAX };
    startAndStop(debugged, source);
    auto const before = debugged.events().errors();
    for (auto const* const expression: { "slow 9000000000000", "guarded 9000000000000" })
    {
        auto const start = std::chrono::steady_clock::now();
        CHECK(answerTo(debugged, expression) == "!it takes too long");
        CHECK(std::chrono::steady_clock::now() - start < 30s);
    }
    CHECK(answerTo(debugged, "guarded 10") == "1: i64");
    CHECK(!debugged.go(ResumeKind::Continue));
    CHECK(debugged.events().output() == "one\nend\n");
    CHECK(debugged.events().errors() == before);
    CHECK(debugged.events().end() == ProgramEnd {});
}

TEST_CASE("Expressions.values_of_any_type")
{
    auto const source = std::string { "uses console\n"
                                      "let show2 (first: 'a) (rest: list<'b>) (both: ('b, 'a)): i64 =\n"
                                      "    println \"in\" # here\n"
                                      "    length rest\n"
                                      "println (show2 1 [\"x\"] (\"y\", 2))\n" };
    auto debugged = Debugged { source };
    startAndStop(debugged, source);
    CHECK(answerTo(debugged, "length rest + 1") == "2: i64");
    CHECK(answerTo(debugged, "first").starts_with("1: "));
    CHECK(answerTo(debugged, "rest").starts_with(R"(["x"]: list<)"));
    CHECK(answerTo(debugged, "both").starts_with(R"(("y", 2): ()"));
    CHECK(answerTo(debugged, "Some both").starts_with(R"(Some ("y", 2): option<)"));
    CHECK(answerTo(debugged, "[first]").starts_with("[1]: list<"));
    CHECK(answerTo(debugged, "fst both :: rest").starts_with(R"(["y"; "x"]: list<)"));
    // Nobody knows here that it is a number.
    CHECK(answerTo(debugged, "first + 1").starts_with("!"));
    CHECK(answerTo(debugged, "first :: rest").starts_with("!"));
}

TEST_CASE("Expressions.of_a_module")
{
    auto world = World { "uses console\nimport Shapes\n"
                         "let show () =\n    let unit = Shapes.unit ()\n    println (toText unit)\n"
                         "println (Shapes.area { w = 2; h = 3 })\nshow ()\n" };
    auto const module = std::filesystem::path { File }.parent_path() / "Shapes.endo";
    world.files.addFile(module,
                        "import Units\n"
                        "type Box = { w: i64; h: i64 }\n"
                        "let private twice (n: i64): i64 = n * 2\n"
                        "let area (box: Box): i64 =\n"
                        "    let result = box.w * box.h\n"
                        "    result * Units.one\n"
                        "let unit (): Units.Unit = { name = \"m\" }\n");
    world.files.addFile(module.parent_path() / "Units.endo", "type Unit = { name: str }\nlet one = 1\n");
    auto const launched = world.launch();
    INFO((launched ? std::string {} : launched.error().back()));
    REQUIRE(launched.has_value());
    auto& session = **launched;
    REQUIRE(session.setBreakpoints(module, at({ 6 })).front().line == 6);
    // What becomes of the files does not matter any more.
    world.files.addFile(module, "nonsense");
    REQUIRE(session.start().has_value());
    REQUIRE(world.events.nextStop());
    auto const textOf = [&](std::string_view expression) {
        auto const value = session.evaluate(0, expression);
        return value ? value->text + ": " + value->type : value.error();
    };
    CHECK(textOf("twice result + Units.one") == "13: i64");
    CHECK(textOf("{ w = box.h; h = 1 }") == "{ w = 3; h = 1 }: Shapes.Box");
    CHECK(textOf("{ box with w = 9 }") == "{ w = 9; h = 3 }: Shapes.Box");

    // A type can come from a module that the file does not import.
    std::ignore = session.setBreakpoints(module, {});
    REQUIRE(session.setBreakpoints(File, at({ 5 })).front().line == 5);
    REQUIRE(session.resume(ResumeKind::Continue).has_value());
    REQUIRE(world.events.nextStop());
    CHECK(textOf("unit") == R"({ name = "m" }: Units.Unit)");
    CHECK(textOf("unit.name") == R"("m": str)");
    CHECK(textOf("toText unit") == "the type of a variable in it has no name in this file");
}

TEST_CASE("Expressions.hidden_functions_of_conditions")
{
    auto const source = std::string { "uses console\n"
                                      "type Port = i64 where self > 0\n"
                                      "let next (n: i64): i64 ensures result > n =\n"
                                      "    n + 1 # here\n"
                                      "let port = Port 80\n"
                                      "println (next 1)\n" };
    auto debugged = Debugged { source, StopAtStart::Yes };
    for (auto line = debugged.walk(ResumeKind::StepIn); auto const each: line)
        CHECK(each != 2);
    auto again = Debugged { source };
    startAndStop(again, source);
    auto const stack = again.session().stack(0, 10);
    REQUIRE(stack.has_value());
    for (auto const& frame: stack->frames)
        CHECK(!frame.function.contains(" where"));
    CHECK(answerTo(again, "n + 1") == "2: i64");
}

// ---- Breakpoints

namespace
{
constexpr auto Loop = std::string_view { "uses console\n"           // 1
                                         "for n in 1..10 do\n"      // 2
                                         "    let square = n * n\n" // 3
                                         "    println square\n"     // 4
                                         "println \"end\"\n" };     // 5

WantedBreakpoint wanted(uint32_t line)
{
    return { .line = line, .condition = {}, .hits = {}, .logMessage = {} };
}
} // namespace

TEST_CASE("Expressions.a_condition_decides_whether_a_program_stops")
{
    auto debugged = Debugged { std::string { Loop } };
    auto breakpoint = wanted(4);
    breakpoint.condition = "square > 10 && n % 2 == 0";
    CHECK(set(debugged, breakpoint).message.empty());
    REQUIRE(debugged.session().start().has_value());
    for (auto const* const n: { "4", "6", "8", "10" })
    {
        auto const stop = debugged.events().nextStop();
        REQUIRE(stop);
        CHECK(stop->problem.empty());
        CHECK(debugged.session().evaluate(0, "n")->text == n);
        REQUIRE(debugged.session().resume(ResumeKind::Continue).has_value());
    }
    CHECK(!debugged.events().nextStop());
}

TEST_CASE("Expressions.a_step_ends_at_a_breakpoint_whose_condition_is_false")
{
    auto debugged = Debugged { std::string { Loop }, StopAtStart::Yes };
    auto breakpoint = wanted(3);
    breakpoint.condition = "n > 100";
    std::ignore = set(debugged, breakpoint);
    REQUIRE(debugged.session().start().has_value());
    REQUIRE(debugged.events().nextStop());
    CHECK(debugged.go(ResumeKind::StepOver) == 3);
    CHECK(debugged.go(ResumeKind::StepOver) == 4);
}

TEST_CASE("Expressions.a_condition_that_cannot_be_used_is_told_and_the_program_stops")
{
    auto const [condition, reason, isKnownBefore] = GENERATE(table<std::string, std::string, bool>({
        { "square", "it is no 'bool'", true },
        { "missing > 1", "unknown name 'missing'", true },
        { "println 1 == ()", "uses console", true },
        { "[1][n] > 0", "check failed: ", false },
    }));
    INFO(condition);
    auto debugged = Debugged { std::string { Loop } };
    auto breakpoint = wanted(4);
    breakpoint.condition = condition;
    auto const answer = set(debugged, breakpoint);
    CHECK(answer.line == 4);
    CHECK(answer.message.contains(reason) == isKnownBefore);
    REQUIRE(debugged.session().start().has_value());
    auto const stop = debugged.events().nextStop();
    REQUIRE(stop);
    CHECK_THAT(stop->problem, ContainsSubstring(condition) && ContainsSubstring(reason));
    CHECK(debugged.line() == 4);
}

TEST_CASE("Expressions.hits_are_counted")
{
    auto debugged = Debugged { std::string { Loop } };
    auto breakpoint = wanted(4);
    breakpoint.condition = "n > 2";
    breakpoint.hits = HitRule { .comparison = HitComparison::Multiple, .number = 3 };
    std::ignore = set(debugged, breakpoint);
    REQUIRE(debugged.session().start().has_value());
    REQUIRE(debugged.events().nextStop());
    CHECK(debugged.session().evaluate(0, "n")->text == "5");
    // An editor sends all breakpoints again for each change of one. That does not start the count anew.
    std::ignore = debugged.session().setBreakpoints(File, std::vector { breakpoint, wanted(5) });
    CHECK(debugged.go(ResumeKind::Continue) == 4);
    CHECK(debugged.session().evaluate(0, "n")->text == "8");
    CHECK(debugged.go(ResumeKind::Continue) == 5);
}

TEST_CASE("Expressions.messages_instead_of_stops")
{
    auto debugged = Debugged { std::string { Loop } };
    auto breakpoint = wanted(4);
    breakpoint.condition = "n <= 2";
    breakpoint.logMessage = R"(n is {n}, "{"<" + toText square + ">"}" \ costs $5)";
    CHECK(set(debugged, breakpoint).message.empty());
    REQUIRE(debugged.session().start().has_value());
    CHECK(!debugged.events().nextStop());
    CHECK(debugged.events().said() == "n is 1, \"<1>\" \\ costs $5\nn is 2, \"<4>\" \\ costs $5\n");
    CHECK(debugged.events().output().starts_with("1\n4\n"));

    auto wrong = Debugged { std::string { Loop } };
    breakpoint.logMessage = "{missing}";
    CHECK_THAT(set(wrong, breakpoint).message, ContainsSubstring("unknown name 'missing'"));
    REQUIRE(wrong.session().start().has_value());
    CHECK(!wrong.events().nextStop());
    CHECK_THAT(wrong.events().said(), ContainsSubstring("unknown name 'missing'"));
}

TEST_CASE("Expressions.several_breakpoints_at_a_line")
{
    auto debugged = Debugged { std::string { Loop } };
    auto telling = wanted(4);
    telling.logMessage = "{n}";
    auto stopping = wanted(4);
    stopping.condition = "n == 3";
    std::ignore = debugged.session().setBreakpoints(File, std::vector { telling, stopping });
    REQUIRE(debugged.session().start().has_value());
    REQUIRE(debugged.events().nextStop());
    CHECK(debugged.events().said() == "1\n2\n3\n");
    CHECK(debugged.session().evaluate(0, "n")->text == "3");
}

TEST_CASE("Expressions.the_wish_to_end_does_not_wait_for_a_condition")
{
    auto debugged = Debugged { "uses console\n"
                               "let rec slow (n: i64): i64 = if n <= 0 then 1 else slow (n - 1)\n"
                               "println \"one\"\n"
                               "for n in 1..1000 do\n"
                               "    println n\n"
                               "println \"end\"\n" };
    auto breakpoint = wanted(5);
    breakpoint.logMessage = "{slow 100000}";
    std::ignore = set(debugged, breakpoint);
    REQUIRE(debugged.session().start().has_value());
    debugged.events().waitForOutput("one");
    debugged.session().terminate();
    CHECK(!debugged.events().nextStop());
    CHECK(debugged.events().end()->exitCode == 130);
    CHECK(!debugged.events().output().contains("end"));
}

TEST_CASE("Expressions.the_message_of_a_breakpoint_is_an_expression")
{
    CHECK(expressionOfMessage("a {b} c") == R"($"a {b} c")");
    CHECK(expressionOfMessage(R"(say "{f "x"}" for $5 \)") == R"($"say \"{f "x"}\" for \$5 \\")");
    CHECK(expressionOfMessage("one\ntwo") == R"($"one\ntwo")");
}
