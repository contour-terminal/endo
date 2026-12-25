// SPDX-License-Identifier: Apache-2.0
#include <core/platform/testing/InMemoryFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <format>
#include <functional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <frontend/Fixes.hpp>
#include <frontend/check/Checker.hpp>
#include <frontend/check/Library.hpp>
#include <frontend/check/ProcessorTime_testing.hpp>
#include <frontend/check/TestEffects.hpp>
#include <frontend/syntax/TestCorpus.hpp>

using namespace endo::frontend;
using core::platform::testing::FileEntry;
using core::platform::testing::InMemoryFileSystem;
using endo::typedtree::Effect;
using endo::typedtree::EffectSet;

namespace
{

constexpr auto Module = std::string_view { "/Lib.endo" };
constexpr auto Script = std::string_view { "/main.endo" };

/// A source, what is reported about it, and what applyFixes() makes of it.
struct Row
{
    std::string_view source;
    std::string_view reports; ///< See reportsOf().
    std::string_view fixed;   ///< Empty if nothing changes.
};

[[nodiscard]] std::vector<CheckResult> resultsOf(std::string_view source,
                                                 std::string_view path,
                                                 std::vector<FileEntry> const& modules = {},
                                                 EffectChecks effects = EffectChecks::On)
{
    auto files = InMemoryFileSystem {};
    for (auto const& module: modules)
        files.addFile(module.path, module.content);
    auto loader = FileModuleSource { files, {} };
    return Checker { builtInLibrary().catalogue, loader, effects }.check(std::string { source }, path);
}

/// @return A line for each message: its severity, if it is no error, its place, the message and the hint.
[[nodiscard]] std::string reportsOf(std::vector<Diagnostic> const& diagnostics)
{
    auto text = std::string {};
    for (auto const& each: diagnostics)
    {
        if (each.severity == Severity::Note)
            text += "note ";
        else if (each.severity == Severity::Warning)
            text += "warning ";
        text += std::format("{}:{} {}{}\n",
                            each.range.line,
                            each.range.column,
                            each.message,
                            each.hint.empty() ? "" : " | " + each.hint);
    }
    return text;
}

/// @return What is left of a source when all fixes are applied until nothing changes.
[[nodiscard]] std::string correctedFully(std::string source, std::string_view path)
{
    constexpr auto MostPasses = 10;
    for ([[maybe_unused]] auto const pass: std::views::iota(0, MostPasses))
    {
        auto next = applyFixes(source, resultsOf(source, path).front().diagnostics);
        if (next == source)
            return source;
        source = std::move(next);
    }
    FAIL_CHECK("the fixes never end: " << source);
    return source;
}

/// Checks messages, hints and fixes.
void check(std::string_view path, std::vector<Row> const& rows)
{
    for (auto const& [source, reports, fixed]: rows)
    {
        INFO(source);
        auto const result = resultsOf(source, path).front();
        CHECK_THAT(reportsOf(result.diagnostics), Catch::Matchers::Equals(std::string { reports }));
        CHECK_THAT(correctedFully(std::string { source }, path),
                   Catch::Matchers::Equals(std::string { fixed.empty() ? source : fixed }));
    }
}

} // namespace

TEST_CASE("EffectRules: exported functions declare what they do", "[frontend][effects]")
{
    check(
        Module,
        {
            { .source = "\nlet load (u: str): result<str, str> = fetch u\n",
              .reports = "2:5 'load' uses fs.write, net and random, since it calls 'fetch' in line 2 | "
                         "write: uses fs.write, net, random\n",
              .fixed = "\nlet load (u: str): result<str, str>\n    uses fs.write, net, random = fetch u\n" },
            { .source = "let load (u: str): result<str, str>\n    uses net\n  = fetch u\n",
              .reports = "1:5 'load' uses fs.write and random, since it calls 'fetch' in line 3 | "
                         "write: uses net, fs.write, random\n",
              .fixed = "let load (u: str): result<str, str>\n    uses net, fs.write, random\n  = fetch u\n" },
            { .source =
                  "let load (u: str): result<str, str> =\n    let r = fetch u\n    println \"done\"\n    r\n",
              .reports = "1:5 'load' uses fs.write, net and random, since it calls 'fetch' in line 2 | "
                         "write: uses console, fs.write, net, random\n"
                         "note 3:5 it also uses console, since it calls 'println' in line 3\n",
              .fixed = "let load (u: str): result<str, str>\n    uses console, fs.write, net, random\n  =\n"
                       "    let r = fetch u\n    println \"done\"\n    r\n" },
            { .source =
                  "let private get (u: str) =\n    fetch u\nlet load (u: str): result<str, str> = get u\n",
              .reports = "3:5 'load' uses fs.write, net and random, since it calls 'get' in line 3 | "
                         "write: uses fs.write, net, random\n"
                         "note 2:5 'get' uses them, since it calls 'fetch' in line 2\n",
              .fixed = "let private get (u: str) =\n    fetch u\nlet load (u: str): result<str, str>\n"
                       "    uses fs.write, net, random = get u\n" },
            // The parentheses around a type belong to the head.
            { .source = "let f (s: str): (unit) = println s\n",
              .reports = "1:5 'f' uses console, since it calls 'println' in line 1 | write: uses console\n",
              .fixed = "let f (s: str): (unit)\n    uses console = println s\n" },
            { .source = "module Inner =\n    let f (s: str): unit =\n        println s\n",
              .reports = "2:9 'f' uses console, since it calls 'println' in line 3 | write: uses console\n",
              .fixed =
                  "module Inner =\n    let f (s: str): unit\n        uses console\n      =\n        println "
                  "s\n" },
            { .source = "let f (x: i64): unit\n    requires x > 0\n  = println x\n",
              .reports = "1:5 'f' uses console, since it calls 'println' in line 3 | write: uses console\n",
              .fixed = "let f (x: i64): unit\n    uses console\n    requires x > 0\n  = println x\n" },
            { .source = "let Level with get (): i64 = 1 and set (v: i64) = println v\n",
              .reports =
                  "1:36 'set' uses console, since it calls 'println' in line 1 | write: uses console\n",
              .fixed = "let Level with get (): i64 = 1 and set (v: i64)\n    uses console = println v\n" },
            { .source = "let f (g: unit -> unit): unit = g ()\n", .reports = "", .fixed = "" },
            { .source = "let map2 (f: 'a -> 'b) (xs: list<'a>): list<'b> = map f xs\n",
              .reports = "",
              .fixed = "" },
            { .source = "let f (x: i64): i64\n    uses none\n  = x\n", .reports = "", .fixed = "" },
            // An interface may promise more than it needs.
            { .source = "let f (x: i64): i64\n    uses net\n  = x\n", .reports = "", .fixed = "" },
            { .source = "let private f () = println 1\n",
              .reports = "warning 1:13 'f' is never used | remove it, or let its name "
                         "begin with '_'\n",
              .fixed = "" },
            { .source = "let private f (x: i64)\n    uses net\n  = x\nlet g (x: i64): i64 = f x\n",
              .reports = "warning 2:10 net is declared, but nothing here uses it | write: uses none\n"
                         "4:5 'g' uses net, since it calls 'f' in line 4 | write: uses net\n",
              .fixed = "let private f (x: i64)\n    uses none\n  = x\nlet g (x: i64): i64 = f x\n" },
        });
}

TEST_CASE("EffectRules: a cause says what it is", "[frontend][effects]")
{
    /// @param type The type of the result.
    auto const reasonOf = [](std::string_view type, std::string_view body) {
        constexpr auto Since = std::string_view { ", since it " };
        auto const source = std::format("let f (h: FileHandle): {} =\n    {}\n", type, body);
        auto const reports = reportsOf(resultsOf(source, Module).front().diagnostics);
        auto const start = reports.find(Since);
        return start == std::string::npos
                   ? reports
                   : reports.substr(start + Since.size(), reports.find(" | ") - start - Since.size());
    };
    constexpr auto Text = std::string_view { "result<str, Error>" };
    CHECK(reasonOf(Text, "(& git status)") == "runs 'git' in line 2");
    CHECK(reasonOf(Text, "(& cat a.txt)") == "runs 'cat' in line 2");
    CHECK(reasonOf(Text, "(& echo a > b.txt)") == "writes to a file in line 2");
    CHECK(reasonOf(Text, "(& echo *.txt)") == "reads the names of files in line 2");
    CHECK(reasonOf(Text, "(& echo ~)") == "reads the home folder in line 2");
    CHECK(reasonOf("result<unit, Error>", "& echo a\n    Ok ()") == "prints in line 2");
    CHECK(reasonOf("unit", "let n = ref 0\n    ignore [n]\n    n <- 1") == "uses the ref 'n' in line 2");
    CHECK(reasonOf("unit", "let use same = h in println 1").starts_with("closes 'same'"));
    CHECK(reasonOf("unit", "let use same = h in ()") == "closes 'same' at the end of its block in line 2");
    CHECK(reasonOf(Text, "(& echo a < b.txt)") == "reads from a file in line 2");
}

TEST_CASE("EffectRules: a call says more than the end of a block", "[frontend][effects]")
{
    constexpr auto Read = std::string_view { "let read (): result<unit, str> =\n"
                                             "    let use h = (File.open \"a.txt\" \"r\")?\n    Ok ()\n" };
    auto const reports = reportsOf(resultsOf(Read, Module).front().diagnostics);
    CHECK(reports.contains("since it calls 'File.open' in line 2"));
    CHECK_FALSE(reports.contains("closes"));
}

TEST_CASE("EffectRules: a property of the shell", "[frontend][effects]")
{
    auto const result = resultsOf("ignore Prompt.layout\n", "/init.endo").front();
    CHECK(reportsOf(result.diagnostics).contains("uses 'Prompt.layout' in line 1"));
}

TEST_CASE("EffectRules: the top-level code of a file", "[frontend][effects]")
{
    check(
        Script,
        {
            { .source = "let x = 1\nprintln x\n",
              .reports = "2:1 this script uses console, since it calls 'println' in line 2 | "
                         "write before the first statement: uses console\n",
              .fixed = "uses console\n\nlet x = 1\nprintln x\n" },
            { .source = "let x = 1\nignore x\n", .reports = "", .fixed = "" },
            { .source = "uses none\n\nignore 1\n", .reports = "", .fixed = "" },
            { .source = "uses console, net\n\nprintln 1\n",
              .reports = "warning 1:15 net is declared, but nothing here uses it | write: uses console\n",
              .fixed = "uses console\n\nprintln 1\n" },
            { .source = "uses net, console, env\n\nprintln 1\n",
              .reports =
                  "warning 1:6 net and env are declared, but nothing here uses them | write: uses console\n",
              .fixed = "uses console\n\nprintln 1\n" },
            { .source = "uses net\n\nignore 1\n",
              .reports = "warning 1:6 net is declared, but nothing here uses it | write: uses none\n",
              .fixed = "uses none\n\nignore 1\n" },
            { .source = "uses net\n\nprintln 1\n",
              .reports = "1:1 this script uses console, since it calls 'println' in line 3 | "
                         "write: uses console\n",
              .fixed = "uses console\n\nprintln 1\n" },
            { .source = "uses process, state\n\ngc type N = { next: ref<option<N>> }\n& git status\n"
                        "let n: N = { next = ref None }\n& cd \"/\"\n",
              .reports = "1:1 this script uses gc, since it builds a 'N' in line 5 | "
                         "write: uses process, state, gc\n",
              .fixed = "uses process, state, gc\n\ngc type N = { next: ref<option<N>> }\n& git status\n"
                       "let n: N = { next = ref None }\n& cd \"/\"\n" },
            // 'process' implies all others but 'state' and 'gc'.
            { .source = "uses process, net\n\n& git status\n", .reports = "", .fixed = "" },
            { .source = "uses process, console\n\n& git status\n", .reports = "", .fixed = "" },
            { .source = "uses process\n\nlet mut n = 0\nlet f () = n <- 1\n& git status\nf ()\n",
              .reports = "1:1 this script uses state, since it uses the variable 'n' in line 3 | "
                         "write: uses process, state\n",
              .fixed = "uses process, state\n\nlet mut n = 0\nlet f () = n <- 1\n& git status\nf ()\n" },
            { .source = "let export Name = \"a\"\n",
              .reports = "1:12 this script uses env and state, since it sets the variable 'Name' in line 1 | "
                         "write before the first statement: uses env, state\n",
              .fixed = "uses env, state\n\nlet export Name = \"a\"\n" },
            // All parts of a program share the environment and the working directory.
            { .source = "uses process\n\n& git status\n& cd \"/\"\n",
              .reports = "1:1 this script uses state, since it runs 'cd' in line 4 | "
                         "write: uses process, state\n",
              .fixed = "uses process, state\n\n& git status\n& cd \"/\"\n" },
            { .source = "& git status\nprintln 1\n",
              .reports = "1:3 this script uses process, since it runs 'git' in line 1 | "
                         "write before the first statement: uses process\n",
              .fixed = "uses process\n\n& git status\nprintln 1\n" },
        });
}

TEST_CASE("EffectRules: a new 'uses' line has its place", "[frontend][effects][fixes]")
{
    auto const fixed = [](std::string_view source) {
        auto const result = applyFixes(source, resultsOf(source, Script).front().diagnostics);
        CHECK(applyFixes(result, resultsOf(result, Script).front().diagnostics) == result);
        return result;
    };
    CHECK(fixed("println 1") == "uses console\n\nprintln 1");
    CHECK(fixed("#!/usr/bin/env endo\nprintln 1\n") == "#!/usr/bin/env endo\nuses console\n\nprintln 1\n");
    CHECK(fixed("# About the file.\n\n# Says it.\n# Twice.\nprintln 1\n")
          == "# About the file.\n\nuses console\n\n# Says it.\n# Twice.\nprintln 1\n");
    CHECK(fixed("# description: says it\n# expect: 1\nprintln 1\n")
          == "# description: says it\n# expect: 1\nuses console\n\nprintln 1\n");
    CHECK(fixed("# Deploy\n# todo: make faster\n# and simpler\nprintln 1\n")
          == "uses console\n\n# Deploy\n# todo: make faster\n# and simpler\nprintln 1\n");
    CHECK(fixed("# expect: 1\n# Says it.\nprintln 1\n")
          == "# expect: 1\nuses console\n\n# Says it.\nprintln 1\n");
    CHECK(fixed("println 1\r\nprintln 2\r\n") == "uses console\r\n\r\nprintln 1\r\nprintln 2\r\n");
    CHECK(fixed("\uFEFFprintln 1\n") == "\uFEFFuses console\n\nprintln 1\n");
}

TEST_CASE("EffectRules: the top-level code of a module is pure", "[frontend][effects]")
{
    check(Module,
          {
              { .source = "println \"a\"\n",
                .reports =
                    "1:1 the top-level code of a module must be pure, but it uses console, since it calls "
                    "'println' in line 1 | move it into a function\n",
                .fixed = "" },
              { .source = "let home = env \"HOME\"\n",
                .reports = "1:12 the top-level code of a module must be pure, but it uses env, since it "
                           "calls 'env' in "
                           "line 1 | move it into a function\n",
                .fixed = "" },
              { .source = "let private r = ref 0\nlet get (): i64\n    uses state\n  = r.value\n",
                .reports = "",
                .fixed = "" },
              { .source = "let private n = 1\nlet x: i64 = n + 1\n", .reports = "", .fixed = "" },
          });
}

TEST_CASE("EffectRules: what may never finish", "[frontend][effects]")
{
    check(
        Module,
        {
            { .source = "let rec f (n: i64): i64 =\n    if n == 7 then 0\n    else f (n * 3 % 11)\n",
              .reports = "1:9 'f' may never finish, since it calls itself in line 3 and nothing shows that "
                         "this ends | "
                         "write 'decreases …' with what gets smaller, or: uses diverge\n",
              .fixed = "" },
            { .source = "let rec gcd (a: i64) (b: i64): i64 = if b == 0 then a else gcd b (a % b)\n"
                        "let g (a: i64): i64 = gcd a 2\n",
              .reports = "1:9 'gcd' may never finish, since it calls itself in line 1 and nothing shows that "
                         "this ends "
                         "| write: decreases b, or: uses diverge\n",
              .fixed = "" },
            { .source = "let f (): unit =\n    while true do ()\n",
              .reports = "1:5 'f' may never finish, since nothing shows that the loop in line 2 ends | "
                         "write 'decreases …' at the start of its body, or: uses diverge\n",
              .fixed = "" },
            { .source = "let f (): unit =\n    println 1\n    while true do ()\n",
              .reports =
                  "1:5 'f' uses console, since it calls 'println' in line 2 | write: uses console, diverge\n"
                  "note 3:5 it may also never finish, since nothing shows that the loop in line 3 ends\n",
              .fixed = "let f (): unit\n    uses console\n  =\n    println 1\n    while true do ()\n" },
            { .source = "let private f () =\n    while true do ()\nlet g (): unit = f ()\n",
              .reports =
                  "1:13 'f' may never finish, since nothing shows that the loop in line 2 ends | write "
                  "'decreases …' at the start of its body, or: uses diverge\n",
              .fixed = "" },
            { .source =
                  "let private f ()\n    uses diverge\n  =\n    while true do ()\nlet g (): unit = f ()\n",
              .reports =
                  "5:5 'g' may never finish, since it calls 'f' in line 5, and nothing shows that 'f' ends | "
                  "write: uses diverge\n"
                  "note 4:5 'f' may never finish, since nothing shows that the loop in line 4 ends\n",
              .fixed = "let private f ()\n    uses diverge\n  =\n    while true do ()\nlet g (): unit\n"
                       "    uses diverge = f ()\n" },
            { .source = "let f (xs: seq<i64>): unit =\n    for x in xs do ()\n",
              .reports = "1:5 'f' may never finish, since it goes through a seq in line 2, and nothing shows "
                         "that the "
                         "seq ends | write: uses diverge\n",
              .fixed = "let f (xs: seq<i64>): unit\n    uses diverge\n  =\n    for x in xs do ()\n" },
            // What is declared goes on like any other effect, also to those that call the caller.
            { .source = "let f (): unit\n    uses diverge\n  = while true do ()\nlet g (): unit = f ()\n"
                        "let h (): unit = g ()\n",
              .reports =
                  "4:5 'g' may never finish, since it calls 'f' in line 4, and nothing shows that 'f' ends | "
                  "write: uses diverge\n"
                  "note 3:5 'f' may never finish, since nothing shows that the loop in line 3 ends\n",
              .fixed = "let f (): unit\n    uses diverge\n  = while true do ()\nlet g (): unit\n"
                       "    uses diverge = f ()\nlet h (): unit\n    uses diverge = g ()\n" },
            // A call of itself is no cause of anything else.
            { .source =
                  "let rec f (xs: list<i64>): unit =\n    match xs with\n    | [] -> ()\n    | x :: rest ->\n"
                  "        f rest\n        println x\n",
              .reports = "1:9 'f' uses console, since it calls 'println' in line 6 | write: uses console\n",
              .fixed = "let rec f (xs: list<i64>): unit\n    uses console\n  =\n    match xs with\n    | [] "
                       "-> ()\n"
                       "    | x :: rest ->\n        f rest\n        println x\n" },
        });
}

TEST_CASE("EffectRules: one mistake is one error", "[frontend][effects]")
{
    auto source = std::string { "let load (u: str): result<str, str> = fetch u\n" };
    for (auto const index: std::views::iota(0, 30))
        source += std::format("let f{} (u: str): result<str, str> = load u\n", index);
    auto const result = resultsOf(source, Module).front();
    CHECK(result.diagnostics.size() == 1);
    // Its fix also corrects those that call it.
    auto const fixed = applyFixes(source, result.diagnostics);
    CHECK(reportsOf(resultsOf(fixed, Module).front().diagnostics).empty());
    check(
        Module,
        { { .source =
                "let a (s: str): unit = println s\nlet b (s: str): unit = a s\nlet c (s: str): unit = b s\n",
            .reports = "1:5 'a' uses console, since it calls 'println' in line 1 | write: uses console\n",
            .fixed = "let a (s: str): unit\n    uses console = println s\nlet b (s: str): unit\n"
                     "    uses console = a s\nlet c (s: str): unit\n    uses console = b s\n" } });

    // Nothing is said about effects as long as something else is wrong.
    auto const wrong = resultsOf("println (1 + \"a\")\nlet f () = println 1\n", Script).front();
    CHECK_FALSE(reportsOf(wrong.diagnostics).contains("uses"));
    CHECK_FALSE(wrong.effects.has_value());
}

TEST_CASE("EffectRules: a function where its effects are not allowed", "[frontend][effects]")
{
    /// A program with one mistake.
    auto const rows = std::vector<Row> {
        { .source = "let run (f: unit -> unit uses net): unit\n    uses net\n  = f ()\nlet private g () = "
                    "run (fun () "
                    "-> println 1)\nlet x: i64 = 1\n",
          .reports = "4:24 this function uses console, but 'run' takes one that uses only net | add console "
                     "to the type "
                     "of the parameter\n",
          .fixed = "" },
        { .source =
              "let private run (f: unit -> unit uses net) = f ()\nlet private go steps = each run steps\n",
          .reports =
              "2:29 the effects of 'steps' are not known, but 'run' takes one that uses only net | write the "
              "type of the parameter: (steps: list<(unit -> unit uses net)>)\n",
          .fixed = "" },
        { .source = "let private hs () = [fun f -> f ()]\nlet private go () =\n    match hs () with\n    | h "
                    ":: _ -> h "
                    "(fun () -> println 1)\n    | [] -> ()\n",
          .reports = "4:19 this function uses console, but 'hs' accepts only functions without effects here "
                     "| write the "
                     "type of the parameter: (f: "
                     "unit -> 'a uses console)\n",
          .fixed = "" },
        { .source = "let later (u: str): (unit -> unit) = fun () -> println u\n",
          .reports =
              "1:38 this function uses console, but its written type allows no effects | write: unit -> unit "
              "uses console\n",
          .fixed = "" },
        { .source = "let later (u: str): unit -> unit = fun () -> println u\n",
          .reports =
              "1:36 this function uses console, but its written type allows no effects | write: unit -> unit "
              "uses console\n",
          .fixed = "" },
        { .source = "let act: unit -> unit = fun () -> println 1\n",
          .reports =
              "1:25 this function uses console, but its written type allows no effects | write: unit -> unit "
              "uses console\n",
          .fixed = "" },
        { .source = "type H = { run: i64 -> unit }\nlet private h = { run = println }\n",
          .reports =
              "2:25 'println' uses console, but the type of the field 'run' allows no effects | write in the "
              "type: run: "
              "i64 -> unit uses console\n",
          .fixed = "" },
        { .source = "type U =\n    | Go of (unit -> unit)\nlet private u = Go (fun () -> println 1)\n",
          .reports = "3:20 this function uses console, but the type of 'Go' allows no effects | add console "
                     "to the type "
                     "of 'Go'\n",
          .fixed = "" },
        { .source = "type Handler = (str -> unit) where true\nlet private h = Handler println\n",
          .reports =
              "2:25 'println' uses console, but the type of 'Handler' allows no effects | add console to the "
              "type of "
              "'Handler'\n",
          .fixed = "" },
        { .source = "let compose (f: 'a -> 'b) (g: 'b -> 'c): 'a -> 'c = fun x -> g (f x)\n",
          .reports = "1:53 'compose' gives out a function that uses 'f', so the type of 'f' has to state "
                     "its effects | "
                     "write (f: 'a -> 'b uses none), or take the last argument too: let compose f g x = …\n",
          .fixed = "" },
        { .source = "let handlers = [fun (s: str) -> println s]\n",
          .reports =
              "1:5 'handlers' holds functions that use console, but its type does not say so | write let "
              "handlers: list<(str -> unit uses console)>\n",
          .fixed = "let handlers: list<(str -> unit uses console)> = [fun (s: str) -> println s]\n" },
        { .source = "let act = fun (s: str): unit -> println s\n",
          .reports = "1:5 'act' holds functions that use console, but its type does not say so | write let "
                     "act: str -> "
                     "unit uses console\n",
          .fixed = "let act: str -> unit uses console = fun (s: str): unit -> println s\n" },
        { .source = "let apply = fun (f: unit -> unit uses net): unit -> ()\n", .reports = "", .fixed = "" },
        { .source = "let private later f = lazy (f ())\n",
          .reports = "1:29 a 'lazy' has to be pure, but this calls 'f', whose effects are not known | write "
                     "(f: unit -> "
                     "'a uses none)\n",
          .fixed = "" },
        { .source = "let private later f = seq { yield (f ()) }\n",
          .reports = "1:36 a 'seq' has to be pure, but this calls 'f', whose effects are not known | write "
                     "(f: unit -> "
                     "'a uses none)\n",
          .fixed = "" },
        { .source = "let private f () =\n    let n = ref 1\n    lazy (n.value)\n",
          .reports =
              "3:11 a 'lazy' has to be pure, but this uses the ref 'n' | read its value before the 'lazy'\n",
          .fixed = "" },
        { .source = "let private later x = fun () -> x\nlet private f (r: ref<i64>) = later r\n",
          .reports = "2:37 'later' keeps this, so it cannot hold a ref | give it the content: r.value\n",
          .fixed = "" },
        { .source =
              "let private later x = fun () -> x\nlet private f (r: ref<i64>) = later (fun () -> r <- 1)\n",
          .reports = "2:31 'later' keeps this, so it cannot be a function that uses state\n",
          .fixed = "" },
        { .source = "let private f (r: ref<i64>) = lazy (snd (r, 1))\n",
          .reports =
              "1:42 a 'lazy' has to be pure, but this uses the ref 'r' | read its value before the 'lazy'\n",
          .fixed = "" },
        { .source = "type A = { n: ref<i64> }\nlet private f (a: A) = lazy (snd (a, 1))\n",
          .reports =
              "2:35 a 'lazy' has to be pure, but this keeps 'a', which holds a ref | take what is needed "
              "out of it before the 'lazy'\n",
          .fixed = "" },
        { .source = "let private f (g: unit -> i64) = lazy (snd (g, 1))\n",
          .reports = "1:45 a 'lazy' has to be pure, but this keeps 'g', whose effects are not known | write "
                     "(g: unit -> i64 uses none)\n",
          .fixed = "" },
        { .source = "let private f () =\n    let helper g = g ()\n    helper (fun () -> println 1)\n    lazy "
                    "(helper "
                    "(fun () -> ()))\n",
          .reports = "4:11 a 'lazy' has to be pure, but this uses console | move 'helper' to the top level\n",
          .fixed = "" },
        { .source = "let private x () = lazy (println 1)\n",
          .reports =
              "1:26 a 'lazy' has to be pure, but this uses console | make it a function: fun () -> …\n",
          .fixed = "" },
        { .source = "let private loop () = while true do ()\nlet private x () = lazy (loop ())\n",
          .reports =
              "1:13 'loop' may never finish, since nothing shows that the loop in line 1 ends | write "
              "'decreases …' at the start of its body, or: uses diverge\n"
              "2:26 a 'lazy' has to end, but this may never finish | make it a function: fun () -> …\n",
          .fixed = "" },
        { .source =
              "let private run (f: unit -> unit uses net) = f ()\nlet private go () = run (fun () -> while "
              "true do ())\n",
          .reports = "2:25 this function may never finish, but 'run' takes one that uses only net | add "
                     "diverge to the "
                     "type of the parameter\n",
          .fixed = "" },
        { .source = "let private x () = seq { yield (env \"A\") }\n",
          .reports =
              "1:33 a 'seq' has to be pure, but this uses env | read what is needed before the 'seq'\n",
          .fixed = "" },
        { .source = "let later (f: unit -> 'a): lazy<'a> = lazy (f ())\n",
          .reports = "1:45 a 'lazy' has to be pure, but this calls 'f', whose effects are not known | write "
                     "(f: unit -> "
                     "'a uses none)\n",
          .fixed = "" },
        { .source = "let (one, all) = (1, [fun (s: str) -> println s])\n",
          .reports = "1:11 'all' holds functions that use console, but its type does not say so | write a "
                     "'let' of its "
                     "own for it: 'let all: list<(str -> unit uses console)>'\n",
          .fixed = "" },
    };
    for (auto const& [source, reports, fixed]: rows)
    {
        INFO(source);
        auto const result = resultsOf(source, Module).front();
        auto diagnostics = result.diagnostics;
        std::erase_if(diagnostics,
                      [](Diagnostic const& each) { return each.message.ends_with("is never used"); });
        CHECK_THAT(reportsOf(diagnostics), Catch::Matchers::Equals(std::string { reports }));
        CHECK_THAT(applyFixes(source, diagnostics),
                   Catch::Matchers::Equals(std::string { fixed.empty() ? source : fixed }));
    }
}

TEST_CASE("EffectRules: unknown effects", "[frontend][effects]")
{
    check(Module,
          {
              { .source = "let f (x: i64): i64\n    uses net, disk\n  = x\n",
                .reports = "2:15 unknown effect 'disk'\n",
                .fixed = "" },
              { .source = "let f (x: i64): i64\n    uses fs\n  = x\n",
                .reports = "2:10 unknown effect 'fs' | write fs.read or fs.write\n",
                .fixed = "" },
              { .source = "let f (g: unit -> unit uses consol): unit = g ()\n",
                .reports = "1:29 unknown effect 'consol' | did you mean 'console'?\n",
                .fixed = "" },
          });
}

TEST_CASE("EffectRules: effects of imported modules", "[frontend][effects]")
{
    auto const tools = FileEntry { .path = "/Tools.endo",
                                   .content = "let shout (s: str): unit = println s\n"
                                              "let say (s: str): unit\n    uses console\n  = println s\n"
                                              "let handlers = [fun (s: str) -> println s]\n"
                                              "let Level with get (): i64 uses env = 1\n"
                                              "type H = { run: str -> unit uses net }\n" };
    auto const effectsOf = [&](std::string_view code) {
        return resultsOf(std::format("import Tools\n{}", code), Script, { tools }).front().effects;
    };
    // Callers believe the head, also a wrong one.
    CHECK(effectsOf("Tools.shout \"a\"\n") == EffectSet {});
    CHECK(effectsOf("Tools.say \"a\"\n") == EffectSet { Effect::Console });
    CHECK(effectsOf("for h in Tools.handlers do h \"a\"\n") == EffectSet { Effect::Console });
    CHECK(effectsOf("ignore Tools.Level\n") == EffectSet { Effect::Env });
    CHECK(effectsOf("let go (h: Tools.H) = h.run \"a\"\ngo { run = ignore }\n") == EffectSet { Effect::Net });
}

TEST_CASE("EffectRules: a module with unknown effects is never pure", "[frontend][effects]")
{
    auto const wrong = FileEntry { .path = "/Wrong.endo",
                                   .content = "let shout (s: str): unit = println s\nlet x: i64 = \"a\"\n" };
    auto const results = resultsOf("import Wrong\nWrong.shout \"a\"\n", Script, { wrong });
    CHECK_FALSE(results.front().effects.has_value());
    CHECK_FALSE(results.front().isCorrect());
    // Without the checks, nothing is claimed.
    CHECK_FALSE(resultsOf("ignore 1\n", Script, {}, EffectChecks::Off).front().effects.has_value());
}

TEST_CASE("EffectRules: a type that is too large", "[frontend][effects]")
{
    auto source = std::string { "let f0 (x: i64) = println x\nlet p0 = (f0, f0)\n" };
    for (auto const index: std::views::iota(1, 11))
        source += std::format("let p{} = (p{}, p{})\n", index, index - 1, index - 1);
    CHECK_THAT(reportsOf(resultsOf(source, Script).front().diagnostics),
               Catch::Matchers::ContainsSubstring(
                   "the type of this is too large, so nothing is known about the functions in it | "
                   "write a type with a name of its own for its parts\n"));
}

TEST_CASE("EffectRules: a text of a ref", "[frontend][effects]")
{
    auto const reportsWith = [](std::string_view code) {
        auto const tools =
            FileEntry { .path = "/Tools.endo",
                        .content = "let show (x: 'a): str = toText x\n"
                                   "let same (x: 'a): 'a = x\n"
                                   "module Inner =\n    let both (x: 'a) (y: 'b): str = toText y\n" };
        auto const results =
            resultsOf(std::format("import Tools\n\nlet later x = lazy (toText x)\nlet r = ref 1\n{}\n", code),
                      Script,
                      { tools });
        CHECK(reportsOf(results.back().diagnostics).empty());
        auto errors = results.front().diagnostics;
        std::erase_if(errors,
                      [](Diagnostic const& each) { return !each.message.contains("a text of this"); });
        return reportsOf(errors);
    };
    CHECK(reportsWith("ignore (later r)")
          == "5:15 'later' makes a text of this, so it cannot hold a ref | give it the content: r.value\n");
    CHECK(reportsWith("ignore (later [r])")
          == "5:15 'later' makes a text of this, so it cannot hold a ref\n");
    // The interface of a module says which functions do that, and of which arguments.
    CHECK(reportsWith("ignore (Tools.show r)")
          == "5:20 'show' makes a text of this, so it cannot hold a ref | give it the content: r.value\n");
    CHECK(reportsWith("ignore (Tools.Inner.both 1 r)").contains("give it the content: r.value"));
    CHECK(reportsWith("ignore (Tools.Inner.both r 1)").empty());
    CHECK(reportsWith("ignore (Tools.same r)").empty());
    CHECK(reportsWith("ignore (Tools.show r.value)").empty());
    // Nobody knows whether there is a ref in a type that is too large to look through.
    CHECK(reportsWith("type T<'a> = { next: option<T<list<'a>>>; value: 'a }\n"
                      "ignore (later { next = None; value = 1 })")
          == "6:15 'later' makes a text of this, but its type is too large to look through, so it may hold a "
             "ref\n");
}

TEST_CASE("EffectRules: a typed line declares nothing", "[frontend][effects]")
{
    auto const result = resultsOf("println 1\n", "").front();
    CHECK(reportsOf(result.diagnostics).empty());
    CHECK(result.effects == EffectSet { Effect::Console });
}

TEST_CASE("EffectRules: a module is looked at anew when its effects change", "[frontend][effects]")
{
    auto files = InMemoryFileSystem {};
    auto const moduleWith = [](std::string_view uses, std::string_view body) {
        return std::format(
            "let private help (s: str) = {1}\nlet say (s: str): unit\n    uses {0}\n  = help s\n",
            uses,
            body);
    };
    files.addFile("/Tools.endo", moduleWith("none", "ignore s"));
    auto loader = FileModuleSource { files, {} };
    auto checker = Checker { builtInLibrary().catalogue, loader, EffectChecks::On };
    auto const run = [&] {
        return checker.check("import Tools\nTools.say \"a\"\n", Script);
    };
    CHECK(run().front().effects == EffectSet {});
    // Only the private function differs: the module is wrong now, and says so.
    REQUIRE(files.writeFile("/Tools.endo", moduleWith("none", "println s")).has_value());
    CHECK(run().back().diagnostics.size() == 2);
    REQUIRE(files.writeFile("/Tools.endo", moduleWith("console", "println s")).has_value());
    CHECK(run().back().diagnostics.empty());
    CHECK(run().front().effects == EffectSet { Effect::Console });
}

TEST_CASE("EffectRules: the programs of the tests", "[frontend][effects]")
{
    constexpr auto MostPasses = 10;
    auto count = 0;
    for (auto const& program: syntax::testing::corpus(ENDO_STRICT_TESTS_DIR))
    {
        if (syntax::testing::isWrongInItsEffects(program))
            continue;
        auto const path = ("/" / syntax::testing::pathOf(program)).generic_string();
        auto const before = resultsOf(program.source, path, {}, EffectChecks::Off).front();
        CHECK_FALSE(before.effects.has_value());
        CHECK(std::ranges::all_of(before.diagnostics, [](auto const& each) { return each.fix.empty(); }));
        if (!before.isCorrect())
            continue;
        ++count;
        INFO(program.name);
        auto source = program.source;
        auto result = resultsOf(source, path).front();
        CHECK(result.effects.has_value());
        for ([[maybe_unused]] auto const pass: std::views::iota(0, MostPasses))
        {
            source = applyFixes(source, result.diagnostics);
            result = resultsOf(source, path).front();
        }
        INFO(source);
        CHECK(applyFixes(source, result.diagnostics) == source);
        // Only what a person has to decide is left.
        auto const isLeft = [](Diagnostic const& each) {
            return each.severity == Severity::Error && !each.message.contains("must be pure")
                   && !each.message.contains("has to") && !each.message.contains("never finish")
                   && !each.message.contains(", but ");
        };
        auto left = result.diagnostics;
        std::erase_if(left, std::not_fn(isLeft));
        INFO(reportsOf(left));
        CHECK(left.empty());
    }
    CHECK(count > 1000);
}

TEST_CASE("EffectRules: the time grows with the program", "[frontend][effects]")
{
    auto const chain = [](int count) {
        auto source = std::string { "let f0 (s: str): unit = println s\n" };
        for (auto const index: std::views::iota(1, count))
            source += std::format("let f{} (s: str): unit = f{} s\n", index, index - 1);
        return source;
    };
    auto const source = chain(1000);
    auto result = std::vector<CheckResult> {};
    CHECK(testing::timeOf([&] { result = resultsOf(source, Module); }) < 10.0);
    REQUIRE(result.front().diagnostics.size() == 1);
    auto const fixed = applyFixes(source, result.front().diagnostics);
    CHECK(resultsOf(fixed, Module).front().diagnostics.empty());
}

TEST_CASE("EffectRules: a session file that the prompt loads still runs", "[frontend][effects]")
{
    auto const reportsAt = [](EffectPlace place) {
        auto const session =
            testing::analysed("let hi () =\n    println 1\nlet f x\n    uses none\n  = println x\nhi ()\n",
                              {},
                              endo::typedtree::FileKind::Session);
        auto reports = Reports {};
        checkEffects({ .file = session.source.file, .catalogue = Catalogue::builtIn(), .imported = {} },
                     session.effects,
                     {},
                     place,
                     ImportedModules::Right,
                     reports);
        auto diagnostics = Diagnostics { "init.endo" };
        std::move(reports).moveTo(diagnostics);
        return reportsOf({ diagnostics.all().begin(), diagnostics.all().end() });
    };
    constexpr auto Expected = std::string_view {
        "{0}3:5 'f' uses console, since it calls 'println' in line 5 | write: uses console\n"
        "{0}6:1 this file uses console, since it calls 'hi' in line 6 | "
        "write before the first statement: uses console\n"
        "note 2:5 'hi' uses it, since it calls 'println' in line 2\n"
    };
    CHECK(reportsAt(EffectPlace::File) == std::format(Expected, ""));
    CHECK(reportsAt(EffectPlace::LoadedSession) == std::format(Expected, "warning "));
    // A function on a typed line can declare something, and then it has to be right.
    CHECK(reportsAt(EffectPlace::TypedLine)
          == "3:5 'f' uses console, since it calls 'println' in line 5 | write: uses console\n");
}

TEST_CASE("EffectRules: the library keeps to its heads", "[frontend][effects]")
{
    auto const diagnostics = checkLibraryEffects(builtInLibrary());
    INFO(reportsOf(diagnostics));
    CHECK(diagnostics.empty());
}

TEST_CASE("EffectRules: nothing that may never end is silent", "[frontend][effects]")
{
    auto const gcd = [](std::string_view word) {
        return std::format("let rec {}gcd (a: i64) (b: i64) = if b == 0 then a else gcd b (a % b)\n", word);
    };
    constexpr auto Loop = std::string_view { "(let mut y = x in while y != 1 do y <- y / 2)" };
    auto const script = std::format("uses none\n\n{}ignore (gcd 12 18)\n", gcd(""));
    auto const module = gcd("private ") + "let go (n: i64): i64 = gcd n 2\n";
    auto const never = std::format("uses none\n\n{}ignore 1\n", gcd(""));
    auto const local = std::format("let f (n: i64): i64 =\n    {}    gcd n 2\n", gcd(""));
    auto const given =
        gcd("private ") + "let go (n: i64): list<i64>\n    uses none\n  = map (gcd n) [1; 2]\n";
    auto const looping = std::format("let private f (x: i64) = {}\nlet go (): unit = f 3\n", Loop);
    auto const lambda = std::format("let private f = fun (x: i64) -> {}\nlet go (): unit = f 3\n", Loop);
    auto const getter = gcd("private ") + "let Level with get (): i64 = gcd 1 2\n";
    auto const before =
        std::format("{}let go (x: i64): unit =\n    ignore (gcd 1 2)\n    {}\n", gcd("private "), Loop);
    auto const check = [](std::string_view text, std::string_view path, std::string_view expected) {
        INFO(text);
        auto diagnostics = resultsOf(text, path).front().diagnostics;
        CHECK_THAT(reportsOf(diagnostics), Catch::Matchers::Equals(std::string { expected }));
        // What helps is for a person to decide.
        CHECK(applyFixes(text, diagnostics) == text);
    };
    auto const message = [](std::string_view place) {
        return std::format(
            "{} 'gcd' may never finish, since it calls itself in line {} and nothing shows that this "
            "ends | write: decreases b, or: uses diverge\n",
            place,
            place.substr(0, place.find(':')));
    };
    constexpr auto OfLoop =
        std::string_view { "{} '{}' may never finish, since nothing shows that the loop in line {} "
                           "ends | write: decreases y, or: {}uses diverge\n" };
    check(script, Script, message("3:9"));
    check(never, Script, message("3:9"));
    check(module, Module, message("1:17"));
    check(local, Module, message("2:13"));
    check(given, Module, message("1:17"));
    check(getter, Module, message("1:17"));
    check(looping, Module, std::format(OfLoop, "1:13", "f", 1, ""));
    check(lambda, Module, std::format(OfLoop, "1:13", "f", 1, "let f: i64 -> unit "));
    check(before, Module, message("1:17") + std::format(OfLoop, "2:5", "go", 4, ""));

    // Another function runs the loop, but its text is in `f`.
    constexpr auto Helped = std::string_view { "let private f (x: i64) =\n    let helper g = g ()\n"
                                               "    helper (fun () -> {})\nlet go (): unit = f 1\n" };
    check(std::format(Helped, Loop), Module, std::format(OfLoop, "1:13", "f", 3, ""));
    check("uses none\n\n" + std::format(Helped, Loop), Script, std::format(OfLoop, "3:13", "f", 5, ""));
    auto const made =
        std::format("let private mk (x: i64) = fun () -> {}\nlet go (): unit = (mk 1) ()\n", Loop);
    // A value is no function that could say it.
    auto const listed = std::format("let private f (x: i64) =\n    let hs = [fun () -> {}]\n"
                                    "    for h in hs do h ()\nlet go (): unit = f 1\n",
                                    Loop);
    check(listed, Module, std::format(OfLoop, "1:13", "f", 2, ""));
    // `mk` ends, but what it gives does not. So whoever calls that has to say it.
    CHECK(reportsOf(resultsOf(made, Module).front().diagnostics)
          == "2:5 'go' may never finish, since it calls 'mk' in line 2, and nothing shows that 'mk' ends | "
             "write: uses diverge\n");

    // The error is in the module, and the program is not right.
    auto const tools = FileEntry { .path = "/Tools.endo", .content = module };
    auto const results = resultsOf("uses none\n\nimport Tools\nignore (Tools.go 5)\n", Script, { tools });
    CHECK_FALSE(results.front().isCorrect());
    CHECK(reportsOf(results.back().diagnostics) == message("1:17"));
}

TEST_CASE("EffectRules: no fix hides a loop that never ends", "[frontend][effects][fixes]")
{
    constexpr auto Wrong = std::string_view { "let mut i = 9\nwhile i > 5 do i <- i + 1\n" };
    auto const reportsAt = [](std::string_view place, std::string_view line, std::string_view uses) {
        return std::format(
            "{} this script may never finish, since nothing shows that the loop in line {} ends | "
            "write 'decreases …' at the start of its body, or: uses {}\n",
            place,
            line,
            uses);
    };
    auto const alone = reportsAt("2:1", "2", "diverge");
    // What it lacks besides is added. A `uses` with nothing to add stays as it is.
    auto const printing = std::format("{}println i\n", Wrong);
    auto const unused = std::format("uses net\n\n{}", Wrong);
    auto const ofUnused = reportsAt("1:1", "4", "diverge");
    auto const both =
        std::string { "2:1 this script may never finish, since nothing shows that the loop in line 2 "
                      "ends | write: uses console, diverge\n"
                      "note 3:1 it also uses console, since it calls 'println' in line 3\n" };
    auto const fixed = std::format("uses console\n\n{}", printing);
    check(Script,
          { { .source = Wrong, .reports = alone, .fixed = "" },
            { .source = unused, .reports = ofUnused, .fixed = "" },
            { .source = printing, .reports = both, .fixed = fixed },
            { .source = fixed, .reports = reportsAt("1:1", "4", "console, diverge"), .fixed = "" } });
}

TEST_CASE("EffectRules: a declared 'diverge' is used by what has a measure", "[frontend][effects]")
{
    check(
        Script,
        {
            { .source = "uses diverge\n\nlet mut x = 9\nwhile x != 1 do x <- x / 2\n",
              .reports = "",
              .fixed = "" },
            { .source = "uses console, diverge\n\nlet rec gcd a b = if b == 0 then a else gcd b (a % b)\n"
                        "println (gcd 12 18)\n",
              .reports = "3:9 'gcd' may never finish, since it calls itself in line 3 and nothing shows that "
                         "this ends "
                         "| "
                         "write: decreases b, or: uses diverge\n",
              .fixed = "" },
            { .source = "uses console, diverge\n\nlet rec gcd a b\n    uses diverge\n  = if b == 0 then a "
                        "else gcd b "
                        "(a % b)\nprintln (gcd 12 18)\n",
              .reports = "",
              .fixed = "" },
            { .source =
                  "uses console\n\nlet rec gcd a b\n    uses diverge\n  = if b == 0 then a else gcd b (a % "
                  "b)\nprintln (gcd 12 18)\n",
              .reports =
                  "1:1 this script may never finish, since it calls 'gcd' in line 6, and nothing shows that "
                  "'gcd' ends | write: uses console, diverge\n"
                  "note 5:27 'gcd' may never finish, since it calls itself in line 5 and nothing shows that "
                  "this "
                  "ends\n",
              .fixed = "uses console, diverge\n\nlet rec gcd a b\n    uses diverge\n  = if b == 0 then a "
                       "else gcd b "
                       "(a % b)\nprintln (gcd 12 18)\n" },
            { .source = "uses diverge\n\nignore 1\n",
              .reports = "warning 1:6 diverge is declared, but nothing here uses it | write: uses none\n",
              .fixed = "uses none\n\nignore 1\n" },
        });
}

TEST_CASE("EffectRules: nothing seems unused while something is wrong", "[frontend][effects]")
{
    auto const hasIdle = [](std::string_view source, std::vector<FileEntry> const& modules = {}) {
        INFO(source);
        auto const result = resultsOf(source, Script, modules).front();
        CHECK(applyFixes(source, result.diagnostics) == source);
        return reportsOf(result.diagnostics).contains("nothing here uses");
    };
    CHECK_FALSE(hasIdle("uses console\n\ntype Handler = { name: str; run: str -> unit }\n"
                        "let handlers = [ { name = \"say\"; run = println } ]\n"
                        "for h in handlers do h.run h.name\n"));
    CHECK_FALSE(hasIdle("uses env\n\nignore (lazy (env \"A\"))\n"));
    CHECK_FALSE(hasIdle("uses net, consol\n\nprintln 1\n"));
    CHECK_FALSE(hasIdle("uses console\n\nimport Tools\nTools.f ()\n",
                        { { .path = "/Tools.endo", .content = "let f (): unit = println 1\n" } }));
}

TEST_CASE("EffectRules: a fix never widens a promise", "[frontend][effects][fixes]")
{
    auto const sandbox = std::string { "let sandbox (f: unit -> unit uses none): unit = f ()\n"
                                       "let go (): unit = sandbox (fun () -> println 1)\n"
                                       "let other (): unit = sandbox (fun () -> ())\n" };
    check(
        Module,
        {
            { .source = sandbox,
              .reports = "2:27 this function uses console, but 'sandbox' accepts only functions without "
                         "effects here | "
                         "add console to the type of the parameter\n",
              .fixed = "" },
            { .source = "let f (x: i64): unit\n    uses none\n  = println x\nlet g (x: i64): unit = f x\n",
              .reports = "1:5 'f' uses console, since it calls 'println' in line 3 | write: uses console\n",
              .fixed = "" },
            // Its caller gets only what it does itself.
            { .source =
                  "let f (x: i64): unit\n    uses none\n  = println x\nlet g (x: i64): unit =\n    f x\n"
                  "    ignore (env \"A\")\n",
              .reports = "1:5 'f' uses console, since it calls 'println' in line 3 | write: uses console\n"
                         "4:5 'g' uses env, since it calls 'env' in line 6 | write: uses env\n",
              .fixed =
                  "let f (x: i64): unit\n    uses none\n  = println x\nlet g (x: i64): unit\n    uses env\n"
                  "  =\n    f x\n    ignore (env \"A\")\n" },
            // A comment can be about any of the names.
            { .source = "let f (x: i64): unit\n    uses net, # for the update\n        env\n  = println x\n",
              .reports = "1:5 'f' uses console, since it calls 'println' in line 4 | write: uses net, env, "
                         "console\n",
              .fixed = "" },
        });
    check(
        Script,
        {
            { .source = "uses none\n\nprintln 1\n",
              .reports =
                  "1:1 this script uses console, since it calls 'println' in line 3 | write: uses console\n",
              .fixed = "" },
            { .source = "uses console, console, net\n\nprintln 1\n",
              .reports = "warning 1:15 console is declared twice | remove one of them\n"
                         "warning 1:24 net is declared, but nothing here uses it | write: uses console\n",
              .fixed = "uses console\n\nprintln 1\n" },
            { .source = "let private_g ()\n    uses net\n  = println 1\nprivate_g ()\nprintln 2\n",
              .reports =
                  "1:5 'private_g' uses console, since it calls 'println' in line 3 | write: uses console\n"
                  "4:1 this script uses console and net, since it calls 'private_g' in line 4 | write before "
                  "the "
                  "first statement: uses console\n"
                  "note 3:5 'private_g' uses console, since it calls 'println' in line 3\n",
              .fixed =
                  "uses console\n\nlet private_g ()\n    uses console\n  = println 1\nprivate_g ()\nprintln "
                  "2\n" },
        });
}

TEST_CASE("EffectRules: a circle is one mistake", "[frontend][effects]")
{
    check(
        Module,
        {
            { .source = "let rec ping (n: i64): i64 = pong n\nand pong (n: i64): i64 = ping n\n",
              .reports = "1:9 'ping' may never finish, since it and 'pong' call each other, and nothing "
                         "shows that this "
                         "ends | write 'decreases …' with what gets smaller, or: uses diverge\n"
                         "note 2:5 'pong' calls itself through the others too\n",
              .fixed = "" },
            { .source =
                  "let rec ping (n: i64): i64\n    uses diverge = pong n\nand pong (n: i64): i64 = ping n\n",
              .reports =
                  "3:5 'pong' may never finish, since it calls 'ping', which leads back to it, in line 3 and "
                  "nothing shows that this ends | write 'decreases …' with what gets smaller, or: uses "
                  "diverge\n",
              .fixed = "" },
        });
}

TEST_CASE("EffectRules: what is not known is an error", "[frontend][effects]")
{
    auto file = testing::analysed("ignore 1\n");
    file.effects.notKnown.push_back({ .line = 1, .column = 1, .endLine = 1, .endColumn = 7 });
    auto reports = Reports {};
    checkEffects({ .file = file.source.file, .catalogue = Catalogue::builtIn(), .imported = {} },
                 file.effects,
                 {},
                 EffectPlace::File,
                 ImportedModules::Right,
                 reports);
    auto diagnostics = Diagnostics { "a.endo" };
    std::move(reports).moveTo(diagnostics);
    CHECK(reportsOf({ diagnostics.all().begin(), diagnostics.all().end() })
          == "1:1 the effects of what is used here are not known\n");
}

TEST_CASE("EffectRules: a function that gives itself a function", "[frontend][effects]")
{
    // The parameter of the result is not one of `f`, and what `f` gives there is known.
    check(Module,
          { { .source = "let rec private f (x: i64)\n    uses none\n  =\n    match x with\n    | 0 -> ()\n"
                        "    | _ -> f (x - 1) (fun () -> ())\n    fun g -> g ()\nlet go (): unit = f 3 (fun "
                        "() -> ())\n",
              .reports = "",
              .fixed = "" } });
}

TEST_CASE("EffectRules: reading what another file can change", "[frontend][effects]")
{
    auto const modules = std::vector<FileEntry> {
        { .path = "/Tools.endo",
          .content = "let mut n: i64 = 1\n"
                     "let mut maybe: option<i64> = None\n"
                     "let cell: ref<i64> = ref 1\n"
                     "type Box = { content: ref<i64> }\n"
                     "let box: Box = { content = cell }\n"
                     "let cells: list<ref<i64>> = [cell]\n"
                     "let level with get (): i64 uses state = n and set (v: i64) uses state = n <- v\n"
                     "let size with get (): i64 = 1\n"
                     "module Inner =\n    let mut m: i64 = 1\n    let fixed: i64 = 2\n"
                     "let one: i64 = 1\n"
                     "let act: unit -> i64 uses state = fun () -> n\n"
                     "let pure: unit -> i64 = fun () -> 1\n"
                     "let bump (): unit\n    uses state\n  = n <- n + 1\n" },
        { .path = "/Same.endo",
          .content = "import Tools\nlet cell: ref<i64> = Tools.cell\nlet pass (): i64\n"
                     "    uses state\n  = Tools.n\n" },
    };
    auto const usesOf = [&](std::string_view head, std::string_view body) {
        auto const source =
            std::format("import Tools\nimport Same\n{}let peek ()\n    uses none\n  = ignore ({})\npeek ()\n",
                        head,
                        body);
        INFO(source);
        auto const results = resultsOf(source, Script, modules);
        for (auto const& module: results | std::views::drop(1))
        {
            INFO(reportsOf(module.diagnostics));
            CHECK(module.diagnostics.empty());
        }
        auto const& peek = results.front();
        INFO(reportsOf(peek.diagnostics));
        CHECK(peek.effects.has_value());
        return !peek.isCorrect() && reportsOf(peek.diagnostics).contains("'peek' uses state");
    };
    for (auto const* const changing: { "Tools.n",
                                       "Tools.maybe",
                                       "$\"{Tools.n}\"",
                                       "(fun () -> Tools.n) ()",
                                       "Tools.cell.value",
                                       "Same.cell.value",
                                       "Same.pass ()",
                                       "Tools.box.content.value",
                                       "map (fun (c: ref<i64>) -> c.value) Tools.cells",
                                       "Tools.level",
                                       "Tools.level <- 2",
                                       "Tools.cell <- 2",
                                       "Tools.Inner.m",
                                       "Tools.act ()",
                                       // What holds a ref can be changed through it.
                                       "Tools.cell",
                                       "Tools.bump ()" })
        CHECK(usesOf("", changing));
    for (auto const* const fixed:
         { "Tools.one", "Tools.size", "Tools.Inner.fixed", "Tools.pure ()", "Tools.bump", "Tools.act" })
        CHECK_FALSE(usesOf("", fixed));
    CHECK(usesOf("open Tools\n", "n"));
    CHECK(usesOf("open Tools with (n)\n", "n"));
    CHECK(usesOf("let alias = Tools.cell\n", "alias.value"));

    // Nobody else can write a variable.
    CHECK(reportsOf(resultsOf("import Tools\nTools.n <- 2\n", Script, modules).front().diagnostics)
              .contains("another file cannot change this"));
    auto const lazy = resultsOf("import Tools\nignore (lazy Tools.n)\n", Script, modules).front();
    CHECK(reportsOf(lazy.diagnostics).contains("a 'lazy' has to be pure, but this uses state"));
    // The message names it.
    auto const get = resultsOf("import Tools\nlet get (): i64 = Tools.n\n", Module, modules).front();
    CHECK(reportsOf(get.diagnostics)
          == "2:5 'get' uses state, since it uses the variable 'n' in line 2 | write: uses state\n");
}

TEST_CASE("EffectRules: a loop belongs to the function whose body has it", "[frontend][effects]")
{
    constexpr auto Given =
        std::string_view { "let f (): (unit -> unit uses diverge) =\n"
                           "    let g: unit -> unit uses diverge = fun () -> while true do ()\n"
                           "    g\n" };
    check(Module, { { .source = Given, .reports = "", .fixed = "" } });
    check(Script, { { .source = Given, .reports = "", .fixed = "" } });
    // Who calls it may never finish.
    check(Module,
          { { .source = "let f (): unit =\n    let g: unit -> unit uses diverge = fun () -> while true do "
                        "()\n    g ()\n",
              .reports =
                  "1:5 'f' may never finish, since it calls 'g' in line 3, and nothing shows that 'g' ends | "
                  "write: uses diverge\n",
              .fixed = "let f (): unit\n    uses diverge\n  =\n    let g: unit -> unit uses diverge = fun () "
                       "-> while "
                       "true "
                       "do ()\n    g ()\n" } });
}

TEST_CASE("EffectRules: a typed line may run for ever", "[frontend][effects]")
{
    for (auto const* const line:
         { "let rec f x = f x\n",
           "let rec gcd a b = if b == 0 then a else gcd b (a % b)\nignore (gcd 1 2)\n",
           "let f () = while true do ()\nlet g () = f ()\ng ()\n",
           "let rec f (n: i64): i64 = g n\nand g (n: i64): i64 = f n\n" })
    {
        INFO(line);
        auto const result = resultsOf(line, "").front();
        CHECK(reportsOf(result.diagnostics).empty());
    }
    CHECK(resultsOf("while true do ()\n", "").front().effects == EffectSet { Effect::Diverge });
    // What is written has to be right.
    CHECK(reportsOf(resultsOf("let f ()\n    uses none\n  = while true do ()\n", "").front().diagnostics)
              .starts_with("1:5 'f' may never finish"));
}

TEST_CASE("EffectRules: messages about endings name what does not end", "[frontend][effects]")
{
    check(
        Module,
        {
            { .source = "let f (xs: seq<i64>): list<i64> = Seq.toList xs\n",
              .reports =
                  "1:5 'f' may never finish, since it goes through a seq with 'Seq.toList' in line 1, and "
                  "nothing "
                  "shows that the seq ends | write: uses diverge\n",
              .fixed = "let f (xs: seq<i64>): list<i64>\n    uses diverge = Seq.toList xs\n" },
            { .source = "let watch (): unit\n    uses console, diverge\n  = while true do println 1\n"
                        "let f (): unit = watch ()\n",
              .reports =
                  "4:5 'f' uses console and diverge, since it calls 'watch' in line 4 | write: uses console, "
                  "diverge\n"
                  "note 4:18 diverge: it may never finish\n"
                  "note 3:5 'watch' may never finish, since nothing shows that the loop in line 3 ends\n",
              .fixed = "let watch (): unit\n    uses console, diverge\n  = while true do println 1\nlet f "
                       "(): unit\n"
                       "    uses console, diverge = watch ()\n" },
        });
}

TEST_CASE("EffectRules: 'process' does not hide a loop of one's own", "[frontend][effects][fixes]")
{
    constexpr auto OfLoop =
        std::string_view { "{} {} may never finish, since nothing shows that the loop in line {} "
                           "ends | write 'decreases …' at the start of its body, or: uses "
                           "process, diverge\n" };
    constexpr auto Loop = std::string_view { "let mut i = 9\nwhile i > 5 do i <- i + 1\n& git status\n" };
    auto const both =
        std::string { "2:1 this script may never finish, since nothing shows that the loop in line 2 "
                      "ends | write: uses process, diverge\n"
                      "note 3:3 it also uses process, since it runs 'git' in line 3\n" };
    auto const fixed = std::format("uses process\n\n{}", Loop);
    check(Script,
          {
              { .source = Loop, .reports = both, .fixed = fixed },
              { .source = fixed, .reports = std::format(OfLoop, "1:1", "this script", 4), .fixed = "" },
              { .source = std::format("uses process, diverge\n\n{}", Loop), .reports = "", .fixed = "" },
              // `process` goes, since nothing needs it, but nothing takes its place.
              { .source = "uses process\n\nprintln 1\nwhile true do ()\n",
                .reports = "1:1 this script may never finish, since nothing shows that the loop in line 4 "
                           "ends | write "
                           "'decreases …' at the start of its body, or: uses console, diverge\n",
                .fixed = "" },
          });
    check(Module,
          {
              { .source = "let f (): unit\n    uses process\n  = while true do ()\nlet g (): unit\n    uses "
                          "process\n  "
                          "= f ()\n",
                .reports = std::format(OfLoop, "1:5", "'f'", 3),
                .fixed = "" },
              { .source = "let rec gcd (a: i64) (b: i64): i64\n    uses process\n  = if b == 0 then a else "
                          "gcd b (a % "
                          "b)\n",
                .reports =
                    "1:9 'gcd' may never finish, since it calls itself in line 3 and nothing shows that this "
                    "ends | "
                    "write: decreases b, or: uses process, diverge\n",
                .fixed = "" },
              // A program can run for ever as well, so who calls one has said enough.
              { .source = "let f (): unit\n    uses diverge\n  = while true do ()\nlet g (): unit\n    uses "
                          "process\n  "
                          "= f ()\n",
                .reports = "",
                .fixed = "" },
              { .source = "let f (xs: seq<i64>): unit\n    uses process\n  = for x in xs do ()\n",
                .reports = "",
                .fixed = "" },
          });
}

TEST_CASE("EffectRules: what is known about a name of a module", "[frontend][effects]")
{
    // The effects come from one analysis, and whose the values are from another one.
    auto files = InMemoryFileSystem {};
    files.addFile("/Tools.endo",
                  "let openIt (p: str): result<FileHandle, str>\n    uses fs.read, fs.write\n"
                  "  = File.open p \"r\"\n");
    auto loader = FileModuleSource { files, {} };
    auto const interfaceWith = [&](EffectChecks effects) {
        auto const file =
            Checker { builtInLibrary().catalogue, loader, effects }.examine("import Tools\n", Script);
        return file.imported.at("Tools");
    };
    for (auto const effects: { EffectChecks::Off, EffectChecks::On })
    {
        auto const isChecked = effects == EffectChecks::On;
        auto const interface = interfaceWith(effects);
        auto const& value = interface->values.at("openIt");
        CHECK(value.type.has_value());
        CHECK(value.sources.hasNew);
        CHECK_FALSE(value.sources.isUnsure);
        CHECK(value.effects.has_value() == isChecked);
        CHECK(value.conditions == Answer::No);
        CHECK(value.waitsForProof == (isChecked ? Answer::No : Answer::NotKnown));
        CHECK(value.furtherEffects == (isChecked ? Answer::No : Answer::NotKnown));
    }
}

TEST_CASE("EffectRules: a session offers each definition of a name", "[frontend][effects]")
{
    auto files = InMemoryFileSystem {};
    auto loader = FileModuleSource { files, {} };
    auto const file = Checker { builtInLibrary().catalogue, loader, EffectChecks::On }.examine(
        "let private hidden () = println 1\nlet f (n: i64) = hidden ()\nlet f (s: str) = s\n"
        "let private f () = println 2\nlet mut n = 1\nlet g () = f ()\n",
        "/init.endo");
    REQUIRE(file.typed.resolved.kind == endo::typedtree::FileKind::Session);
    REQUIRE(file.typed.effects.has_value());
    auto const interface = interfaceOf(file.typed, "session:1", file.imported, &file.ownership);
    auto const effectsOf = [&](std::string const& name) {
        return interface.values.at(name).effects.value().type.arrows.at(0).own;
    };
    CHECK_FALSE(interface.values.contains("hidden"));
    CHECK(effectsOf("f") == EffectSet { Effect::Console });
    CHECK(effectsOf("f:2") == EffectSet {});
    CHECK_FALSE(interface.values.contains("f:3"));
    CHECK(interface.values.at("n").effects.value().get.value().own == EffectSet { Effect::State });
}

TEST_CASE("EffectRules: conditions", "[frontend][effects]")
{
    auto const messagesFor = [](std::string_view source) {
        return testing::messages(resultsOf(std::string { source }, "/a.endo", {}).front().diagnostics);
    };
    // One that only reads the variables around it is pure, also at the top level of a script.
    CHECK(messagesFor(
              "let mut n = 0\nwhile n < 3 do\n    invariant n <= 3\n    decreases 3 - n\n    n <- n + 1\n")
              .empty());
    CHECK(messagesFor("let r = ref 0\nassert r.value == 0\n").empty());
    CHECK(messagesFor("let mut n = 0\nlet next () uses state =\n    n <- n + 1\n    assert n > 0\n    "
                      "n\nignore (next ())\n")
              .contains("a condition has to be pure, but this uses"));
    CHECK(messagesFor("let g (): i64 uses net = 1\nlet f (n: i64): i64\n    requires g () > 0\n  = n\n")
              .contains("a condition has to be pure, but this uses net"));
}
