// SPDX-License-Identifier: Apache-2.0
// What the verifier says about whole programs. Each program that is right stands beside one that is wrong in
// the same way: a proof for the second one would be the worst mistake of all.
#include <core/Environment.hpp>
#include <core/platform/NativeFileSystem.hpp>
#include <core/testing/ScopedTempDir.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include <frontend/check/TestLowering.hpp>
#include <platform/CaptureOutput.hpp>
#include <verifier/Questions.hpp>
#include <verifier/Z3Solver.hpp>

using namespace endo::verifier;

namespace
{

std::optional<std::string> runProgram(std::string const& program, std::span<std::string const> arguments)
{
    auto output = endo::platform::captureOutput(program, arguments, core::LiveEnvironment {});
    return output ? std::optional { std::move(output->standardOutput) } : std::nullopt;
}

/// @return For each mark of a program its kind, and `!` for one that is not proven.
[[nodiscard]] std::string verdictsOn(std::string_view source)
{
    static auto const folder = core::testing::ScopedTempDir { "endo_verifier" };
    static auto const solver =
        Z3Solver::open(ENDO_TEST_Z3, runProgram, core::platform::NativeFileSystem::instance(), folder.path());
    if (!solver)
        SKIP("ENDO_TEST_Z3 names no Z3");

    auto const lowered = endo::frontend::testing::lowered(source);
    INFO(endo::frontend::testing::textOf(lowered));
    REQUIRE(lowered.tree.has_value());
    auto const about = questionsAbout(*lowered.tree);
    auto text = std::string {};
    for (auto const& question: about.questions)
    {
        auto const verdict = question.claim ? (*solver)->decide(about.terms, question)
                                            : std::expected<Verdict, SolverError> { Verdict {} };
        REQUIRE(verdict.has_value());
        text += std::format("{}{}{}",
                            text.empty() ? "" : ", ",
                            toString(lowered.tree->mark(question.mark).kind),
                            verdict->answer == Answer::Proven ? "" : "!");
    }
    return text;
}

struct Row
{
    std::string_view source;
    std::string_view verdicts;
};

} // namespace

TEST_CASE("verifier.programs")
{
    auto const [source, verdicts] = GENERATE(values<Row>({
        // Conditions
        { "let f (a: u8) (b: u8) = if b != 0 then a / b else 0\n", "divisionByZero" },
        { "let f (a: u8) (b: u8) = if b != 1 then a / b else 0\n", "divisionByZero!" },
        { "let f (a: u8) (b: u8) = if b == 0 then 0 else a % b\n", "divisionByZero" },
        { "let f (a: u8) (b: u8) = if b == 0 then a % b else 0\n", "divisionByZero!" },
        { "let f (a: u8) (b: u8) = b != 0 && a / b > 1\n", "divisionByZero" },
        { "let f (a: u8) (b: u8) = b != 0 || a / b > 1\n", "divisionByZero!" },
        { "let f (a: u8) (b: u8) = b == 0 || a / b > 1\n", "divisionByZero" },
        { "let f (a: u8) (b: u8) = not (b == 0) && a / b > 1\n", "divisionByZero" },
        // The limits of numbers
        { "let f (n: i64) = if n < 100 then n + 1 else n\n", "overflow" },
        { "let f (n: i64) = if n > 100 then n + 1 else n\n", "overflow!" },
        { "let f (n: u8) = i64 n + 1\n", "overflow" },
        { "let f (n: i64) = -n\n", "overflow!" },
        { "let f (n: i64) = if n > 0 then -n else n\n", "overflow" },
        { "let f (a: i64) (b: i64) = if b > 0 then a / b else 0\n", "overflow, divisionByZero" },
        // The least number divided by -1 does not fit.
        { "let f (a: i64) (b: i64) = if b < 0 then a / b else 0\n", "overflow!, divisionByZero" },
        { "let f (n: i64) = if n >= 0 && n < 256 then u8 n else 0\n", "narrowing" },
        { "let f (n: i64) = if n >= 0 && n <= 256 then u8 n else 0\n", "narrowing!" },
        { "let f (a: bigint) (b: bigint) = a * b + a\n", "" },
        // Lists
        { "let f (xs: list<i64>) (i: i64) = if i >= 0 && i < length xs then xs[i] else 0\n", "index" },
        { "let f (xs: list<i64>) (i: i64) = if i >= 0 && i <= length xs then xs[i] else 0\n", "index!" },
        { "let f (xs: list<i64>) (i: i64) = if i < length xs then xs[i] else 0\n", "index!" },
        { "let f (xs: list<str>) = if xs != [] then xs[0] else \"\"\n", "index" },
        { "let f (xs: list<str>) = if xs == [] then xs[0] else \"\"\n", "index!" },
        { "let f () = [1; 2; 3][2]\n", "index" },
        { "let f () = [1; 2; 3][3]\n", "index!" },
        { "let f (xs: list<i64>) = (0 :: xs)[0]\n", "index" },
        { "let f (xs: list<i64>) = (0 :: xs)[1]\n", "index!" },
        { "let f (xs: list<i64>) (ys: list<i64>) = if length xs > 2 then (xs @ ys)[2] else 0\n", "index" },
        { "let f (xs: list<i64>) (ys: list<i64>) = if length xs > 2 then (xs @ ys)[3] else 0\n", "index!" },
        // Patterns
        { "let f (xs: list<i64>) =\n    match xs with\n    | [] -> 0\n    | _ -> xs[0]\n", "index" },
        { "let f (xs: list<i64>) =\n    match xs with\n    | [] -> xs[0]\n    | _ -> 0\n", "index!" },
        { "let f (xs: list<i64>) =\n    match xs with\n    | _ :: _ :: _ -> xs[1]\n    | _ -> 0\n", "index" },
        { "let f (xs: list<i64>) =\n    match xs with\n    | _ :: _ -> xs[1]\n    | _ -> 0\n", "index!" },
        { "let f (n: u8) =\n    match n with\n    | 0 -> 1\n    | d -> 100 / d\n", "divisionByZero" },
        { "let f (n: u8) =\n    match n with\n    | 1 -> 1\n    | d -> 100 / d\n", "divisionByZero!" },
        { "let f (n: u8) =\n    match n with\n    | d when d > 0 -> 100 / d\n    | _ -> 0\n",
          "divisionByZero" },
        { "let f (n: u8) =\n    match n with\n    | d when d > 0 -> 0\n    | d -> 100 / d\n",
          "divisionByZero!" },
        { "let f (o: option<u8>) =\n    match o with\n    | Some 0 -> 0\n    | Some d -> 100 / d\n    | None "
          "-> 0\n",
          "divisionByZero" },
        { "let f (o: option<u8>) =\n    match o with\n    | Some 1 -> 0\n    | Some d -> 100 / d\n    | None "
          "-> 0\n",
          "divisionByZero!" },
        { "let f (p: (u8, u8)) =\n    match p with\n    | (_, 0) -> 0\n    | (a, b) -> a / b\n",
          "divisionByZero" },
        { "let f (p: (u8, u8)) =\n    match p with\n    | (0, _) -> 0\n    | (a, b) -> a / b\n",
          "divisionByZero!" },
        { "let f (n: u8) =\n    match n with\n    | 0 | 1 -> 0\n    | d -> 100 / (d - 1)\n",
          "divisionByZero, overflow" },
        { "let f (n: u8) =\n    match n with\n    | 0 | 2 -> 0\n    | d -> 100 / (d - 1)\n",
          "divisionByZero!, overflow" },
        // Records
        { "type R = { d: u8 }\nlet f (r: R) = if r.d != 0 then 1 / r.d else 0\n", "divisionByZero" },
        { "type R = { d: u8; e: u8 }\nlet f (r: R) = if r.d != 0 then 1 / r.e else 0\n", "divisionByZero!" },
        { "type R = { d: u8 }\nlet f () =\n    let r = { d = 2 }\n    1 / r.d\n", "divisionByZero" },
        { "type R = { d: u8 }\nlet f (r: R) =\n    let s = { r with d = 0 }\n    if r.d != 0 then 1 / s.d "
          "else 0\n",
          "divisionByZero!" },
        // Loops
        { "let f (xs: list<i64>) =\n    for i in 0 .. length xs - 1 do ignore xs[i]\n", "overflow, index" },
        { "let f (xs: list<i64>) =\n    for i in 0 .. length xs do ignore xs[i]\n", "index!" },
        { "let f () =\n    let mut n = 0\n    while n < 10 do\n        n <- n + 1\n    100 / n\n",
          "overflow, overflow, divisionByZero" },
        { "let f () =\n    let mut n = 0\n    while n < 10 do\n        n <- n + 1\n    100 / (n - 10)\n",
          "overflow, overflow, divisionByZero!, overflow" },
        { "let f () =\n    let mut n = 5\n    while n > 0 do\n        n <- n - 1\n    100 / n\n",
          "overflow, overflow, divisionByZero!" },
        { "let f () =\n    let mut n: u8 = 1\n    for _ in 1 .. 3 do n <- 0\n    100 / n\n",
          "divisionByZero!" },
        { "let f () =\n    let mut n: u8 = 1\n    for _ in 1 .. 3 do ()\n    100 / n\n", "divisionByZero" },
        { "let f (stop: bool) =\n    let mut n: u8 = 1\n    while true do\n        n <- 0\n        if stop "
          "then break\n"
          "    100 / n\n",
          "divisionByZero!" },
        // Assignments
        { "let f (c: bool) =\n    let mut n: u8 = 1\n    if c then n <- 2\n    100 / n\n", "divisionByZero" },
        { "let f (c: bool) =\n    let mut n: u8 = 1\n    if c then n <- 0\n    100 / n\n",
          "divisionByZero!" },
        { "let f () =\n    let mut n: u8 = 0\n    n <- 1\n    100 / n\n", "divisionByZero" },
        { "let f () =\n    let mut n: u8 = 1\n    n <- 0\n    100 / n\n", "divisionByZero!" },
        // What has passed a check. The sum is at most `a`.
        { "let f (a: u8) (b: u8) = a / b + a % b\n", "overflow, divisionByZero!, divisionByZero" },
        // Leaving early
        { "let f (o: option<u8>) (d: u8): option<u8> =\n    if d == 0 then None? else ()\n    Some (100 / "
          "d)\n",
          "divisionByZero" },
        { "let f (o: option<u8>) (d: u8): option<u8> =\n    if d == 1 then None? else ()\n    Some (100 / "
          "d)\n",
          "divisionByZero!" },
        { "let f (d: u8) =\n    if d == 0 then unreachable\n    100 / d\n", "unreachable!, divisionByZero" },
        { "let f (n: u8) = if n > 255 then unreachable else n\n", "unreachable" },
        // Code that runs later
        { "let f (d: u8) = if d != 0 then fun (n: u8) -> n / d else fun (n: u8) -> n\n", "divisionByZero" },
        { "let f (d: u8) = if d != 0 then fun (d: u8) -> 1 / d else fun (n: u8) -> n\n", "divisionByZero!" },
        // A `finally` runs also if the check in the body has failed.
        { "let f (d: u8) =\n    try ignore (100 / d)\n    finally ignore (50 / d)\n",
          "divisionByZero!, divisionByZero!" },
        { "let f (d: u8) =\n    try ignore (100 / d)\n    finally ()\n    50 / d\n",
          "divisionByZero!, divisionByZero" },
        // What functions give is not known, and what of the top level can change, neither.
        { "let g (): u8 = 1\nlet f () = 100 / g ()\n", "divisionByZero!" },
        { "let mut d: u8 = 1\nlet f () = if d != 0 then 100 / d else 0\n", "divisionByZero!" },
        { "let r: ref<u8> = ref 1\nlet f () = if r.value != 0 then 100 / r.value else 0\n",
          "divisionByZero!" },
        // Floats never are proven to be something.
        { "let f (x: f64) = i64 x\n", "narrowing!" },
        { "let f (x: f64) = if x == x then 1 else unreachable\n", "unreachable!" },
        // Built-in functions
        { "let f (n: i64) = if n > -5 then abs n else 0\n", "overflow" },
        { "let f (n: i64) = abs n\n", "overflow!" },
        { "let f (n: u8) = 100 / max n 1\n", "divisionByZero" },
        { "let f (n: u8) = 100 / min n 1\n", "divisionByZero!" },
        { "let f (xs: list<i64>) = if isEmpty xs then 0 else xs[0]\n", "index" },
        { "let f (xs: list<i64>) = if isEmpty xs then xs[0] else 0\n", "index!" },
        // Powers
        { "let f (n: u8) = i64 n ** 3\n", "overflow, negativeExponent" },
        { "let f (n: i64) (e: i64) = n ** e\n", "overflow!, negativeExponent!" },
    }));
    CAPTURE(source);
    CHECK(verdictsOn(source) == verdicts);
}
