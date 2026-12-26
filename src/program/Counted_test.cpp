// SPDX-License-Identifier: Apache-2.0
#include <core/platform/testing/InMemoryFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <chrono>
#include <expected>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <codegen/CompiledModule.hpp>
#include <codegen/Compiler.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/Lowering.hpp>
#include <frontend/check/Modules.hpp>
#include <frontend/check/TestFixes.hpp>
#include <runtime/Host.hpp>
#include <runtime/Session.hpp>

using namespace endo;

namespace
{

/// Collects what programs print.
class TestHost final: public runtime::Host
{
  public:
    platform::WriteResult write(runtime::Stream /*stream*/, std::string_view text) noexcept override
    {
        output += text;
        return platform::WriteResult::Complete;
    }

    platform::WriteResult flush() noexcept override { return platform::WriteResult::Complete; }

    [[nodiscard]] runtime::CtrlC takeInterrupt() noexcept override { return runtime::CtrlC::NotPressed; }

    std::string output;
};

/// How a program ran.
struct Ran
{
    std::string output;      ///< What it printed, or why it did not run.
    uint32_t left = 0;       ///< How many counted values it left over.
    double milliseconds = 0; ///< How long it took, without compiling it.
};

using Compile = std::expected<codegen::CompiledModule, codegen::CompileError> (*)(typedtree::Tree const&);

std::expected<codegen::CompiledModule, codegen::CompileError> collected(typedtree::Tree const& tree)
{
    return codegen::compile(tree, {});
}

std::expected<codegen::CompiledModule, codegen::CompileError> counted(typedtree::Tree const& tree)
{
    return codegen::compileCounted(tree, {});
}

/// Runs a program of one file, which uses no module of the library.
Ran run(std::string source, Compile compile)
{
    auto const files = core::platform::testing::InMemoryFileSystem {};
    auto modules = frontend::FileModuleSource { files, {} };
    auto text = frontend::testing::withEffects(std::move(source), modules, "/w/t.endo");
    auto checker =
        frontend::Checker { frontend::Catalogue::builtIn(), modules, frontend::DefaultEffectChecks };
    auto const checked = checker.check(std::move(text), "/w/t.endo");
    REQUIRE(checked.size() == 1);
    for (auto const& each: checked.front().diagnostics)
        if (each.severity == frontend::Severity::Error)
            FAIL(each.message);
    REQUIRE(checked.front().tree != nullptr);
    auto module = compile(*checked.front().tree);
    if (!module)
        return { .output = module.error().message };

    auto host = TestHost {};
    auto session = runtime::Session::create({}, host);
    REQUIRE(session.has_value());
    auto const start = std::chrono::steady_clock::now();
    auto const ending = session->run(*std::move(module));
    auto const time = std::chrono::duration<double, std::milli> { std::chrono::steady_clock::now() - start };
    if (!ending)
        return { .output = "defect: " + ending.error() };
    auto const left = session->countedObjects();
    REQUIRE(left.has_value());
    return { .output = host.output + (std::holds_alternative<runtime::Completed>(*ending) ? "" : "it failed"),
             .left = *left,
             .milliseconds = time.count() };
}

constexpr auto Lists = std::string_view { R"(
let rec turnOnto (behind: list<i64>) (xs: list<i64>): list<i64> =
    match xs with
    | [] -> behind
    | first :: rest -> turnOnto (first :: behind) rest
let rec mapOnto (taken: list<i64>) (f: i64 -> i64) (xs: list<i64>): list<i64> =
    match xs with
    | [] -> turnOnto [] taken
    | first :: rest -> mapOnto (f first :: taken) f rest
let rec filterOnto (taken: list<i64>) (isWanted: i64 -> bool) (xs: list<i64>): list<i64> =
    match xs with
    | [] -> turnOnto [] taken
    | first :: rest when isWanted first -> filterOnto (first :: taken) isWanted rest
    | _ :: rest -> filterOnto taken isWanted rest
let rec sumOnto (sum: i64) (xs: list<i64>): i64 =
    match xs with
    | [] -> sum
    | first :: rest -> sumOnto (sum + first) rest
let numbers (count: i64): list<i64> =
    let mut xs: list<i64> = []
    for i in 1 .. count do xs <- (count - i + 1) :: xs
    xs
)" };

constexpr auto Trees = std::string_view { R"(
type Tree = | Leaf | Node of Tree * i64 * Tree
let rec build (depth: i64): Tree =
    if depth == 0 then Leaf else Node (build (depth - 1), depth, build (depth - 1))
let rec total (tree: Tree): i64 =
    match tree with
    | Leaf -> 0
    | Node (left, value, right) -> total left + value + total right
)" };

/// A program with its functions in front.
std::string with(std::string_view functions, std::string_view statements)
{
    return std::format("{}{}", functions, statements);
}

} // namespace

TEST_CASE("Counted.programs_give_the_same_with_both_kinds_of_memory_and_leave_nothing")
{
    auto const source = GENERATE(
        with("", "println (1 + 2)\n"),
        with("",
             "let f (x: i64): i64 = if x > 3 && x < 9 || x == 1 then x * 2 else x\nprintln (f 4)\nprintln (f "
             "9)\n"),
        with(Lists, "println (sumOnto 0 (numbers 100))\n"),
        with(Lists, "println (sumOnto 0 (mapOnto [] (fun (x: i64) -> x * 2) (numbers 100)))\n"),
        with(Lists, "println (sumOnto 0 (filterOnto [] (fun (x: i64) -> x % 3 == 0) (numbers 100)))\n"),
        // Used twice, never, and only on one of two ways.
        with(Lists, "let f (xs: list<i64>): i64 = sumOnto 0 xs + sumOnto 1 xs\nprintln (f (numbers 10))\n"),
        with(Lists, "let f (xs: list<i64>) (n: i64): i64 = n\nprintln (f (numbers 10) 3)\n"),
        with(Lists,
             "let f (xs: list<i64>) (b: bool): i64 = if b then sumOnto 0 xs else 7\n"
             "println (f (numbers 10) true)\nprintln (f (numbers 10) false)\n"),
        with(Lists,
             "let f (xs: list<i64>) (b: bool): bool = b && sumOnto 0 xs > 3\n"
             "let show (b: bool): i64 = if b then 1 else 0\n"
             "println (show (f (numbers 10) true))\nprintln (show (f (numbers 10) false))\n"),
        // In a loop, and in a variable that changes.
        with(Lists,
             "let f (n: i64): i64 =\n    let xs = numbers 5\n    let mut sum = 0\n"
             "    for i in 1 .. n do sum <- sum + sumOnto i xs\n    sum\nprintln (f 4)\nprintln (f 0)\n"),
        with(Lists,
             "let f (n: i64): i64 =\n    let mut xs = numbers 5\n"
             "    for i in 1 .. n do xs <- mapOnto [] (fun (x: i64) -> x + 1) xs\n    sumOnto 0 xs\n"
             "println (f 4)\nprintln (f 0)\n"),
        with(Lists,
             "let f (n: i64): i64 =\n    let mut xs = numbers 5\n    xs <- numbers n\n    xs <- numbers 2\n  "
             "  n\n"
             "println (f 4)\n"),
        // Patterns that look deeper, and that fail in the middle.
        with(Lists,
             "let f (xs: list<i64>): i64 =\n    match xs with\n    | [] -> 0\n    | [one] -> one\n"
             "    | 1 :: second :: _ -> second\n    | first :: rest when first > 5 -> sumOnto 0 rest\n    | "
             "all -> sumOnto 100 all\n"
             "println (f [])\nprintln (f [4])\nprintln (f [1; 2; 3])\nprintln (f [6; 2; 3])\nprintln (f [2; "
             "2; 3])\n"),
        with(Lists,
             "let f (pair: (list<i64>, i64)): i64 =\n    match pair with\n    | (a :: _, 1) -> a\n    | "
             "(xs, n) -> sumOnto n xs\n"
             "println (f ([5; 6], 1))\nprintln (f ([5; 6], 2))\nprintln (f ([], 1))\n"),
        with(Lists,
             "let f (xs: list<list<i64>>): i64 =\n    match xs with\n    | inner :: _ -> sumOnto 0 inner\n   "
             " | [] -> 0\n"
             "println (f [numbers 3; numbers 4])\n"),
        with(Trees, "println (total (build 6))\n"),
        with(Trees,
             "let rec grow (tree: Tree): Tree =\n    match tree with\n    | Leaf -> Node (Leaf, 1, Leaf)\n"
             "    | Node (l, v, r) -> Node (grow l, v + 1, grow r)\nlet t = build 4\nprintln (total (grow "
             "t))\nprintln (total t)\n"));
    CAPTURE(source);
    auto const expected = run(source, collected);
    auto const found = run(source, counted);
    CHECK_THAT(found.output, Catch::Matchers::Equals(expected.output));
    // A top-level value lives as long as the program.
    CHECK((found.left == 0 || source.contains("\nlet t = ")));
}

TEST_CASE("Counted.what_is_missing_is_refused")
{
    CHECK_THAT(run("println (length [1; 2])\n", counted).output,
               Catch::Matchers::StartsWith("not supported yet"));
    CHECK_THAT(run("let f (s: str): list<str> = [s]\nprintln 1\n", counted).output,
               Catch::Matchers::StartsWith("not supported yet"));
}

// Only if it is asked for by its name, in a release build on a quiet machine.
TEST_CASE("Counted.speed", "[.speed]")
{
    auto const [name, source] = GENERATE_COPY(table<std::string, std::string>({
        { "map",
          with(
              Lists,
              "let go (times: i64): i64 =\n    let mut xs = numbers 1000000\n"
              "    for i in 1 .. times do xs <- mapOnto [] (fun (x: i64) -> x + 1) xs\n    sumOnto 0 xs\n") },
        { "map_shared",
          with(Lists,
               "let go (times: i64): i64 =\n    let xs = numbers 1000000\n    let mut sum = 0\n"
               "    for i in 1 .. times do\n        let ys = mapOnto [] (fun (x: i64) -> x + 1) xs\n"
               "        match ys with\n        | first :: _ -> sum <- sum + first\n        | [] -> ()\n    "
               "sum + sumOnto 0 xs\n") },
        { "filter",
          with(Lists,
               "let go (times: i64): i64 =\n    let xs = numbers 1000000\n    let mut sum = 0\n"
               "    for i in 1 .. times do\n        let ys = filterOnto [] (fun (x: i64) -> x % 2 == 0) xs\n"
               "        match ys with\n        | first :: _ -> sum <- sum + first\n        | [] -> ()\n    "
               "sum + sumOnto 0 xs\n") },
        { "tree",
          with(Trees,
               "let go (times: i64): i64 =\n    let mut sum = 0\n"
               "    for i in 1 .. times do sum <- sum + total (build 17)\n    sum\n") },
    }));
    auto const time = [&](Compile compile) {
        auto const once = [&](int times) {
            auto times5 = std::vector<double> {};
            for ([[maybe_unused]] auto const each: std::views::iota(0, 5))
                times5.push_back(run(source + std::format("println (go {})\n", times), compile).milliseconds);
            std::ranges::nth_element(times5, times5.begin() + 2);
            return times5[2];
        };
        return (once(12) - once(2)) / 10;
    };
    auto const old = time(collected);
    auto const now = time(counted);
    WARN(std::format("{:11} collected {:7.2f} ms   counted {:7.2f} ms   {:.2f}", name, old, now, now / old));
}
