// SPDX-License-Identifier: Apache-2.0
// What the verifier says about whole programs. Each program that is right stands beside one that is wrong in
// the same way: a proof for the second one would be the worst mistake of all.
#include <core/platform/NativeFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <filesystem>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include <frontend/check/Library.hpp>
#include <frontend/check/Lowering.hpp>
#include <frontend/check/TestLowering.hpp>
#include <verifier/Proofs.hpp>
#include <verifier/Questions.hpp>
#include <verifier/TestSolver.hpp>

using namespace endo::verifier;

namespace
{

/// @return For each mark of a program its kind, and `!` for one that is not proven.
[[nodiscard]] std::string verdictsOn(std::string_view source)
{
    auto& solver = testing::theSolver();
    auto const lowered = endo::frontend::testing::lowered(source);
    INFO(endo::frontend::testing::textOf(lowered));
    REQUIRE(lowered.tree.has_value());
    auto const about = questionsAbout(*lowered.tree);
    auto text = std::string {};
    for (auto const& question: about.questions)
    {
        if (question.kind == QuestionKind::Contradiction)
        {
            auto const answer = solver.decide(about.terms, question);
            REQUIRE(answer.has_value());
            if (answer->answer == Answer::Proven)
                text += text.empty() ? "contradiction" : ", contradiction";
            continue;
        }
        auto const verdict = question.claim ? solver.decide(about.terms, question)
                                            : std::expected<Verdict, SolverError> { Verdict {} };
        REQUIRE(verdict.has_value());
        text += std::format("{}{}{}",
                            text.empty() ? "" : ", ",
                            question.mark ? toString(lowered.tree->mark(*question.mark).kind) : "elsewhere",
                            verdict->answer == Answer::Proven ? "" : "!");
    }
    return text;
}

/// @return The names of the functions, and `loop` for each loop, that end since a guess is proven. Only for
/// those
///         that can repeat.
[[nodiscard]] std::string endingsIn(std::string_view source)
{
    auto const lowered = endo::frontend::testing::lowered(source);
    REQUIRE(lowered.tree.has_value());
    auto const endings =
        findEndings(*lowered.tree, {}, testing::theSolver(), [](Repetition const&) { return true; });
    REQUIRE(endings.has_value());
    auto text = std::string {};
    auto const add = [&](std::string_view name) {
        text += std::format("{}{}", text.empty() ? "" : " ", name);
    };
    for (auto const& each: endings->shown)
    {
        if (each.loop)
            add("loop");
        for (auto const& function: each.functions)
            add(function.name);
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
        // A number that does not fit says nothing about the places that are reached without it.
        { "type R = { d: u8 }\nlet f (c: bool) (n: u8) =\n    if c then\n        let r = { d = 255 + n + 1 "
          "}\n"
          "        ignore r.d\n    100 / n\n",
          "overflow!, overflow!, divisionByZero!" },
        { "type R = { d: u8 }\nlet f (c: bool) (n: u8) =\n    let mut k: u8 = 0\n"
          "    if c then k <- { d = 255 + n + 1 }.d\n    assert n > 0\n    k\n",
          "overflow!, overflow!, assert!" },
        { "let f (c: bool) (n: u8) =\n    let mut k: u8 = 0\n    if c then k <- [255 + n + 1][0]\n"
          "    assert n > 0\n    k\n",
          "index, overflow!, overflow!, assert!" },
        { "let f (c: bool) (n: u8) =\n    let mut k: u8 = 0\n    if c then k <- (255 + n + 1 :: [k])[0]\n"
          "    assert n > 0\n    k\n",
          "index, overflow!, overflow!, assert!" },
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
        // But each value that it gets fulfils the condition of its type.
        { "let mut d: (u8 where self > 0) = 1\nlet f () = 100 / d\n", "divisionByZero, ensures" },
        { "let mut d: (u8 where self < 9) = 1\nlet f () = 100 / d\n", "divisionByZero!, ensures" },
        { "let mut d: (u8 where self > 0) = 1\nlet f (n: u8) =\n    d <- n\n    100 / d\n",
          "where!, divisionByZero, ensures" },
        { "let mut low: u8 = 1\nlet mut d: (u8 where self > low) = 2\nlet f () = 100 / d\n",
          "divisionByZero!, ensures" },
        { "let r: ref<u8> = ref 1\nlet f () = if r.value != 0 then 100 / r.value else 0\n",
          "divisionByZero!" },
        // A value of the top level that nobody can change is known, also in the functions behind it.
        { "let d: u8 = 5\nlet f (n: u8) = n / d\n", "divisionByZero" },
        { "let d: u8 = 0\nlet f (n: u8) = n / d\n", "divisionByZero!" },
        { "type R = { d: u8 }\nlet r = { d = 5 }\nlet x = 100 / r.d\n", "divisionByZero" },
        { "type R = { d: u8 }\nlet r = { d = 0 }\nlet x = 100 / r.d\n", "divisionByZero!" },
        { "type R = { d: ref<u8> }\nlet r = { d = ref 5 }\nlet x = 100 / r.d.value\n", "divisionByZero!" },
        // Built-in functions
        { "let f (n: i64) = if n > -5 then abs n else 0\n", "overflow" },
        { "let f (n: i64) = abs n\n", "overflow!" },
        { "let f (n: u8) = 100 / max n 1\n", "divisionByZero" },
        { "let f (n: u8) = 100 / min n 1\n", "divisionByZero!" },
        { "let f (xs: list<i64>) = if isEmpty xs then 0 else xs[0]\n", "index" },
        { "let f (xs: list<i64>) = if isEmpty xs then xs[0] else 0\n", "index!" },
        // Powers
        { "let f (n: u8) = i64 n ** 3\n", "overflow, negativeExponent" },
        { "let x = 2 ** 10\n", "overflow, negativeExponent" },
        { "let x = 2 ** 62\n", "overflow, negativeExponent" },
        { "let x = 2 ** 63\n", "overflow!, negativeExponent" },
        { "let f (x: f64) = abs x\n", "overflow" },
        { "let f (n: i64) (e: i64) = n ** e\n", "overflow!, negativeExponent!" },
    }));
    CAPTURE(source);
    CHECK(verdictsOn(source) == verdicts);
}

TEST_CASE("verifier.floats")
{
    auto const [source, verdicts] = GENERATE(values<Row>({
        // Two infinities can cancel out.
        { "let f (x: f64) (y: f64) = x + y\n", "notANumber!" },
        { "let f (x: f64) (y: f64) = if x < 1e300 && x > -1e300 then x + y else 0.0\n", "notANumber" },
        { "let f (x: f64) (y: f64) = if x >= 0.0 && y >= 0.0 then x + y else 0.0\n", "notANumber" },
        { "let f (x: f64) (y: f64) = if x >= 0.0 && y >= 0.0 then x - y else 0.0\n", "notANumber!" },
        { "let f (x: f64) (y: f64) = if x >= 0.0 && y <= 0.0 then x - y else 0.0\n", "notANumber" },
        // 0 / 0, and 0 times infinity.
        { "let f (x: f64) (y: f64) = x / y\n", "notANumber!" },
        { "let f (x: f64) (y: f64) = if y != 0.0 then x / y else 0.0\n", "notANumber!" },
        { "let f (x: f64) (y: f64) = if y > 1.0 && y < 9.0 then x / y else 0.0\n", "notANumber" },
        { "let f (x: f32) (y: f32) = if y > 1.0 && y < 9.0 then x * y else 0.0\n", "notANumber" },
        { "let f (x: f64) = if x < 9.0 then x % 2.0 else 0.0\n", "notANumber!" },
        { "let f (x: f64) = if x < 9.0 && x > -9.0 then x % 2.0 else 0.0\n", "notANumber" },
        { "let f (x: f64) = if x >= 0.0 then x ** 0.5 else 0.0\n", "notANumber" },
        { "let f (x: f64) = x ** 0.5\n", "notANumber!" },
        // What is computed is known.
        { "let f (n: u8) = 1.0 / f64 n + 1.0 / f64 n\n", "notANumber" },
        { "let f (n: i64) (x: f64) = if n > 0 && x < 1.0 && x > 0.0 then x / f64 n else 0.0\n",
          "notANumber" },
        { "let f (n: bigint) (x: f64) = if n > bigint 0 && x > 0.0 then x / f64 n else 0.0\n",
          "notANumber!" },
        { "let f (x: f64) = if x > 1.0 && x + 1.0 < 2.0 then unreachable else 0\n", "unreachable" },
        { "let f (x: f64) = if x > 1.0 && x + 1.0 <= 2.5 then unreachable else 0\n", "unreachable!" },
        { "let f (x: f64) = if abs x < 0.0 then unreachable else 0\n", "overflow, unreachable" },
        // The usual surprises: rounding, and two zeros that are equal, although 1 divided by them is not.
        { "let x = if 0.1 + 0.2 == 0.3 then unreachable else 0\n", "unreachable" },
        { "let f (x: f64) = if x == 0.0 && 1.0 / x < 0.0 then unreachable else 0\n", "unreachable!" },
        { "let f (x: f64) = if x + 1.0 == x && x < 1e15 && x > -1e15 then unreachable else 0\n",
          "unreachable" },
        // Every value is a number.
        { "let f (x: f64) = if x == x then 1 else unreachable\n", "unreachable" },
        { "let f (x: f64) (y: f64) = if x < y || x == y || x > y then 1 else unreachable\n", "unreachable" },
        // Conversions drop the fraction.
        { "let f (x: f64) = i64 x\n", "narrowing!" },
        { "let f (x: f64) = if x > -1.0 && x < 256.0 then u8 x else 0\n", "narrowing" },
        { "let f (x: f64) = if x >= -1.0 && x < 256.0 then u8 x else 0\n", "narrowing!" },
        { "let f (x: f64) = if x > -1.0 && x <= 256.0 then u8 x else 0\n", "narrowing!" },
        { "let f (x: f64) = if x >= -9223372036854775808.0 && x < 9223372036854775808.0 then i64 x else 0\n",
          "narrowing" },
        { "let f (x: f64) = if x >= -9223372036854775808.0 && x <= 9223372036854775808.0 then i64 x else 0\n",
          "narrowing!" },
        { "let f (x: f32) = if x >= -2147483648.0 && x < 2147483648.0 then i32 x else 0\n", "narrowing" },
        { "let f (x: f64) = bigint x\n", "narrowing!" },
        { "let f (x: f64) = if x < 1e300 && x > -1e300 then bigint x else bigint 0\n", "narrowing" },
        // In a list, a record and a contract
        { "type P = { x: f64; y: f64 }\nlet f (p: P) = if p.y > 1.0 && p.y < 2.0 then p.x / p.y else 0.0\n",
          "notANumber" },
        { "let f (total: f64) (n: i64): f64\n    requires n > 0\n  = total / f64 n\n", "notANumber" },
        { "let f (total: f64) (n: i64): f64\n    requires n >= 0\n  = total / f64 n\n", "notANumber!" },
        { "let f (xs: list<f64>) = sum xs\n", "overflow, notANumber!" },
        { "let f (xs: list<u8>) = sum (map i64 xs)\n", "overflow!, notANumber" },
    }));
    CAPTURE(source);
    CHECK(verdictsOn(source) == verdicts);
}

TEST_CASE("verifier.where_elements_come_from")
{
    auto const [source, verdicts] = GENERATE(values<Row>({
        // A literal
        { "let x = map (fun (n: u8) -> 100 / n) [1; 2; 5]\n", "divisionByZero" },
        { "let x = map (fun (n: u8) -> 100 / n) [1; 0; 5]\n", "divisionByZero!" },
        { "let f (xs: list<u8>) = map (fun n -> 100 / n) xs\n", "divisionByZero!" },
        // A range
        { "let x = map (fun n -> n * 2) [1..5]\n", "overflow" },
        { "let x = map (fun n -> 100 / n) [1..5]\n", "overflow, divisionByZero" },
        { "let x = map (fun n -> 100 / n) [0..5]\n", "overflow, divisionByZero!" },
        { "let f (n: i64) = map (fun i -> i + 1) [1..n]\n", "overflow!" },
        { "let f (n: i64) = map (fun i -> i - 1) [1..n]\n", "overflow" },
        { "let x = [for n in [1..5] -> 100 / n]\n", "overflow, divisionByZero" },
        { "let x = for n in [1..5] do ignore (100 / (n - 3))\n", "overflow, divisionByZero!, overflow" },
        // An empty one
        { "let x = map (fun n -> 100 / n) [5..1]\n", "overflow, divisionByZero" },
        // What was filtered
        { "let f (xs: list<u8>) = xs |> filter (fun n -> n > 0) |> map (fun n -> 100 / n)\n",
          "divisionByZero" },
        { "let f (xs: list<u8>) = xs |> filter (fun n -> n < 9) |> map (fun n -> 100 / n)\n",
          "divisionByZero!" },
        { "let f (xs: list<u8>) (d: u8) = xs |> filter (fun n -> n > d) |> map (fun n -> 100 / n)\n",
          "divisionByZero" },
        // What was computed
        { "let f (xs: list<u8>) = xs |> map (fun n -> i64 n + 1) |> map (fun n -> 100 / n)\n",
          "overflow, divisionByZero, overflow" },
        { "let f (xs: list<u8>) = xs |> map (fun n -> i64 n) |> map (fun n -> 100 / n)\n",
          "overflow, divisionByZero!" },
        // In another order, and only some
        { "let x = [3; 1; 2] |> sort |> reverse |> take 2 |> map (fun (n: u8) -> 100 / n)\n",
          "divisionByZero" },
        { "let x = [3; 0; 2] |> sort |> reverse |> take 2 |> map (fun (n: u8) -> 100 / n)\n",
          "divisionByZero!" },
        { "let x = ([1; 2; 3] |> map (fun (n: u8) -> n))[2]\n", "index" },
        { "let x = ([1; 2; 3] |> map (fun (n: u8) -> n))[3]\n", "index!" },
        { "let x = ([1; 2; 3] |> filter (fun (n: u8) -> n > 1))[0]\n", "index!" },
        // Other functions, and the other parameter of fold
        { "let x = fold 0 (fun (sum: i64) (n: i64) -> 100 / n) [1; 2]\n", "overflow, divisionByZero" },
        { "let x = fold 0 (fun (sum: i64) (n: i64) -> 100 / sum) [1; 2]\n", "overflow, divisionByZero!" },
        { "let x = exists (fun (n: u8) -> 100 / n > 3) [1; 2]\n", "divisionByZero" },
        // A condition on the parameter of the function has to hold for each element, and for no other value.
        { "let x = map (fun (n: i64 where self > 0) -> 100 / n) [1; 2]\n",
          "requires, overflow, divisionByZero" },
        { "let x = map (fun (n: i64 where self > 0) -> 100 / n) [1; 0]\n",
          "requires!, overflow, divisionByZero" },
        { "let f (xs: list<i64>) = map (fun (n: i64 where self > 0) -> n) xs\n", "requires!" },
        { "let f (xs: list<(i64 where self > 0)>) = xs |> map (fun (n: i64 where self > 0) -> n)\n",
          "requires" },
        { "let f (xs: list<(i64 where self > 0)>) = xs |> map (fun (n: i64 where self > 1) -> n)\n",
          "requires!" },
        { "let f (xs: list<i64>) = xs |> filter (_ > 2) |> each (fun (n: i64 where self > 1) -> ())\n",
          "requires" },
        { "let f (xs: list<i64>) (k: i64) = xs |> filter (_ > k) |> map (fun (n: i64 where self > k) -> n)\n",
          "requires" },
        { "let x = fold 0 (fun (sum: i64 where self >= 0) (n: i64) -> n) [1; 2]\n", "requires!" },
        // Nobody calls it.
        { "let x = sortBy (fun (n: i64 where self > 0) -> n) []\n", "contradiction, requires" },
        { "let g (h: i64 -> i64) = h 0\nlet x = g (fun (n: i64 where self > 0) -> n)\n", "requires!" },
        // A function with a name can be called from elsewhere.
        { "let inverse (n: u8) = 100 / n\nlet x = map inverse [1; 2]\n", "divisionByZero!" },
        // Nothing wrong follows from a list that no program gets to see.
        { "let f (n: u8) = [1 / n] |> map (fun (k: u8) -> 100 / k)\n", "divisionByZero!, divisionByZero!" },
        { "let f (b: i64) =\n    let xs = map (fun (n: i64) -> n + b) [1; 2]\n    100 / b\n",
          "overflow!, overflow, divisionByZero!" },
        // Sizes and times
        { "let x = 1KB + 2MB\n", "overflow" },
        { "let f (n: i64) = Size.fromKB n\n", "overflow!" },
        { "let x = 100 / (Size.fromKB 1).bytes\n", "overflow, divisionByZero, overflow" },
        { "let x = 2h + 30min\n", "overflow" },
    }));
    CAPTURE(source);
    CHECK(verdictsOn(source) == verdicts);
}

TEST_CASE("verifier.guessed_endings")
{
    /// A source, and whether each thing in it that repeats ends, in the order of the source.
    auto const [source, ends] = GENERATE(table<std::string, std::string>({
        { "let rec fact (n: i64): i64 = if n <= 1 then 1 else n * fact (n - 1)\n", "fact" },
        { "let rec fact (n: i64): i64 = if n == 0 then 1 else n * fact (n - 1)\n", "" },
        { "let rec fact (n: u8): u8 = if n == 0 then 1 else n * fact (n - 1)\n", "fact" },
        { "let rec fib (n: i64): i64 = if n < 2 then n else fib (n - 1) + fib (n - 2)\n", "fib" },
        { "let rec half (n: i64): i64 = if n <= 1 then 0 else 1 + half (n / 2)\n", "half" },
        { "let rec half (n: i64): i64 = if n <= 0 then 0 else 1 + half (n - n / 2)\n", "" },
        // The distance of two parameters
        { "let rec up (i: i64) (n: i64): i64 = if i >= n then 0 else up (i + 1) n\n", "up" },
        { "let rec up (i: i64) (n: i64): i64 = if i >= n then 0 else up (i + 1) (n + 1)\n", "" },
        // Another parameter than the first, and one call of two that does not get smaller
        { "let rec f (a: i64) (n: i64): i64 = if n <= 0 then a else f (a + 1) (n - 1)\n", "f" },
        { "let rec f (n: i64): i64 = if n <= 0 then 0 elif n > 5 then f (n - 1) else f n\n", "" },
        // With what is required, and as a value, where nobody knows the arguments
        { "let rec f (n: i64): i64\n    requires n >= 0\n  = if n == 0 then 0 else f (n - 1)\n", "f" },
        { "let rec f (n: i64): i64 = if n <= 0 then 0 else fold 0 (fun a g -> g (n - 1)) [f]\n", "" },
        // Two that call each other
        { "let rec isEven (n: u8): bool = if n == 0 then true else isOdd (n - 1)\n"
          "and isOdd (n: u8): bool = if n == 0 then false else isEven (n - 1)\n",
          "isEven isOdd" },
        { "let rec isEven (n: i64): bool = if n == 0 then true else isOdd (n - 1)\n"
          "and isOdd (n: i64): bool = if n == 0 then false else isEven (n - 1)\n",
          "" },
        // A local one
        { "let f (n: i64) =\n    let rec go (k: i64): i64 = if k <= 0 then 0 else go (k - 1)\n    go n\n",
          "go" },
        // Loops
        { "let f (n: i64) =\n    let mut i = 0\n    while i < n do\n        i <- i + 1\n", "loop" },
        { "let f (n: i64) =\n    let mut i = n\n    while i > 0 do\n        i <- i - 1\n", "loop" },
        { "let f (n: i64) =\n    let mut i = n\n    while i <> 0 do\n        i <- i - 1\n", "" },
        { "let f (n: u8) =\n    let mut i = n\n    while i <> 0 do\n        i <- i - 1\n", "loop" },
        { "let f (n: i64) (b: bool) =\n    let mut i = 0\n    while b && i < n do\n        i <- i + 2\n",
          "loop" },
        { "let f (n: i64) =\n    let mut i = 0\n    while i < n do\n        if i == 7 then i <- 8\n", "" },
        { "let f (b: bool) =\n    while b do\n        ()\n", "" },
    }));
    CAPTURE(source);
    CHECK(endingsIn(source) == ends);
}

TEST_CASE("verifier.contracts")
{
    auto const [source, verdicts] = GENERATE(values<Row>({
        // Inside of a function, its `requires` is known.
        { "let f (a: u8) (b: u8): u8\n    requires b > 0\n  = a / b\n", "divisionByZero" },
        { "let f (a: u8) (b: u8): u8\n    requires a > 0\n  = a / b\n", "divisionByZero!" },
        // Conditions that never hold together are told, since they prove everything.
        { "let f (a: u8) (b: u8): u8\n    requires a > 9\n    requires a < 9\n  = a / b\n",
          "contradiction, divisionByZero" },
        { "let f (a: u8) (b: u8): u8\n    requires a > 9\n    requires a < 11\n  = a / b\n",
          "divisionByZero!" },
        // A call that breaks a condition does not make the condition a contradiction.
        { "let same (n: i64): i64\n    requires n > 0\n  = n\nlet f () =\n    assert same 0 == 0\n    1\n",
          "requires!, assert" },
        // What a variable can be is asked at each assignment, and known in each round.
        { "let f (n: i64) =\n    let mut k: (i64 where self > 0) = 1\n    k <- 2\n    k <- n\n    k\n",
          "ensures, where, where!" },
        { "let f (n: i64) =\n    let mut k: (i64 where self > 0) = 9\n    while n / k > 5 do\n"
          "        if k > 1 then k <- k - 1\n        else break\n    100 / k\n",
          "ensures, overflow, divisionByZero, overflow, where, overflow, divisionByZero" },
        { "let f (n: i64) =\n    let mut k: (i64 where self > 0) = 9\n    for i in 1..n do\n"
          "        println (100 / k)\n        k <- i\n    100 / k\n",
          "ensures, overflow, divisionByZero, where, overflow, divisionByZero" },
        // Another variable in the condition can change, so nothing is known in the next round.
        { "let f (n: i64) =\n    let mut low = 1\n    let mut k: (i64 where self >= low) = 9\n    while n > "
          "k do\n"
          "        assert k >= low\n        low <- 20\n        k <- 21\n    k\n",
          "ensures, assert!, where" },
        // Who calls it has to make sure of it.
        { "let f (n: i64): i64\n    requires n > 0\n  = n\nlet g () = f 1\n", "requires" },
        { "let f (n: i64): i64\n    requires n > 0\n  = n\nlet g () = f 0\n", "requires!" },
        { "let f (n: i64): i64\n    requires n > 0\n  = n\nlet g (n: i64) = if n > 0 then f n else 0\n",
          "requires" },
        { "let f (n: i64): i64\n    requires n > 0\n  = n\nlet g (n: i64) = if n > -1 then f n else 0\n",
          "requires!" },
        { "let f (n: i64): i64\n    requires n > 0\n  = n\nlet g () = f 1 + f 0\n",
          "requires, requires!, overflow" },
        // The arguments are those of the call, also if names are the same.
        { "let f (a: i64) (b: i64): i64\n    requires a < b\n  = a\nlet g (a: i64) (b: i64) = if a < b then "
          "f a b "
          "else 0\n",
          "requires" },
        { "let f (a: i64) (b: i64): i64\n    requires a < b\n  = a\nlet g (a: i64) (b: i64) = if a < b then "
          "f b a "
          "else 0\n",
          "requires!" },
        { "let f ((a, b): (i64, i64)): i64\n    requires a < b\n  = a\nlet g () = f (1, 2)\n", "requires" },
        { "let f ((a, b): (i64, i64)): i64\n    requires a < b\n  = a\nlet g () = f (2, 1)\n", "requires!" },
        // As a value, it can get any argument.
        { "let f (n: i64): i64\n    requires n > 0\n  = n\nlet g () = map f [1]\n", "requires!" },
        { "let f (a: i64) (n: i64): i64\n    requires n > 0\n  = n\nlet g () = f 1\n", "requires!" },
        // Local functions
        { "let g () =\n    let f (n: i64): i64\n        requires n > 0\n      = n\n    f 1\n", "requires" },
        { "let g () =\n    let f (n: i64): i64\n        requires n > 0\n      = n\n    f 0\n", "requires!" },
        { "let g () =\n    let f (n: i64): i64\n        requires n > 0\n      = n\n    map f [1]\n",
          "requires!" },
        // What a function promises is proven in it, and known behind a call.
        { "let f (n: i64): i64\n    ensures result >= n\n  = n\n", "ensures" },
        { "let f (n: i64): i64\n    ensures result > n\n  = n\n", "ensures!" },
        { "let f (n: i64): i64\n    ensures result >= 0 && result >= n\n  = if n > 0 then n else 0\n",
          "ensures" },
        { "let f (n: i64): i64\n    ensures result >= 0 && result >= n\n  = if n > 5 then n else 0\n",
          "ensures!" },
        { "let f (): u8\n    ensures result > 0\n  = 1\nlet g () = 100 / f ()\n", "ensures, divisionByZero" },
        { "let f (): u8\n    ensures result < 9\n  = 1\nlet g () = 100 / f ()\n",
          "ensures, divisionByZero!" },
        // Also if it leaves early.
        { "let f (n: option<u8>): option<i64>\n    ensures result != Some 1000\n  = Some (i64 n?)\n",
          "ensures, ensures" },
        { "let f (n: option<u8>): option<i64>\n    ensures result != None\n  = Some (i64 n?)\n",
          "ensures!, ensures" },
        // Numbers in conditions have no limits.
        { "let f (n: i64): i64\n    requires n + 1 > n\n  = n\nlet g (n: i64) = f n\n", "requires" },
        { "let f (a: i64) (b: i64): i64\n    requires a + b <= 100 && a >= 0 && b >= 0\n  = a + b\n",
          "overflow" },
        { "let f (a: i64) (b: i64): i64\n    requires a + b <= 100 && a >= 0\n  = b - 1\n", "overflow!" },
        { "let f (a: u8) (b: i64): bool\n    requires a == b\n  = b < 256\nlet g () = f 7 7\n", "requires" },
        // Recursion may use what the function promises.
        { "let rec f (n: i64): i64\n    requires n >= 0\n    ensures result == n\n"
          "  = if n == 0 then 0 else f (n - 1) + 1\n",
          "requires, overflow, overflow, ensures" },
        { "let rec f (n: i64): i64\n    requires n >= 0\n    ensures result == n\n"
          "  = if n == 0 then 1 else f (n - 1) + 1\n",
          "requires, overflow, overflow, ensures!" },
        { "let rec f (n: i64): i64\n    requires n > 0\n  = if n == 0 then 0 else f (n - 1)\n",
          "requires!, overflow" },
        // Statements
        { "let f (n: i64) =\n    assert n == n\n    ()\n", "assert" },
        { "let f (n: u8) =\n    assert n > 0\n    100 / n\n", "assert!, divisionByZero" },
        { "let f (n: u8) =\n    assume n > 0 because \"so\"\n    100 / n\n", "assume!, divisionByZero" },
        { "let f (n: u8) =\n    assume n > 1 because \"so\"\n    100 / (n - 2)\n",
          "assume!, divisionByZero!, overflow" },
        { "let f () =\n    let mut n = 1\n    n <- 2\n    assert n == 2\n    n\n", "assert" },
        { "let f () =\n    let mut n = 1\n    n <- 2\n    assert n == 1\n    n\n", "assert!" },
        // An `invariant` holds in front of the loop, and each round keeps it.
        { "let f () =\n    let mut n = 0\n    while n < 10 do\n        invariant n <= 10\n        n <- n + "
          "1\n"
          "    assert n == 10\n    n\n",
          "invariant, invariant, overflow, assert" },
        { "let f () =\n    let mut n = 0\n    while n < 10 do\n        invariant n <= 9\n        n <- n + 1\n"
          "    n\n",
          "invariant, invariant!, overflow" },
        { "let f () =\n    let mut n = 11\n    while n < 10 do\n        invariant n <= 10\n        n <- n + "
          "1\n"
          "    n\n",
          "invariant!, invariant, overflow" },
        { "let f () =\n    let mut n = 0\n    while n < 10 do\n        invariant n <= 10\n        n <- n + "
          "2\n"
          "    n\n",
          "invariant, invariant!, overflow" },
        // Also if a round ends early.
        { "let f (c: bool) =\n    let mut n = 0\n    while n < 10 do\n        invariant n <= 10\n"
          "        if c then\n            n <- 10\n            continue\n        n <- n + 1\n    n\n",
          "invariant, invariant, invariant, overflow" },
        { "let f (c: bool) =\n    let mut n = 0\n    while n < 10 do\n        invariant n <= 10\n"
          "        if c then\n            n <- 11\n            continue\n        n <- n + 1\n    n\n",
          "invariant, invariant!, invariant, overflow" },
        // Behind a `break` it need not hold.
        { "let f (c: bool) =\n    let mut n = 0\n    while n < 10 do\n        invariant n <= 10\n"
          "        if c then\n            n <- 11\n            break\n        n <- n + 1\n"
          "    assert n <= 10\n    n\n",
          "invariant, invariant, overflow, assert!" },
        // In a `for` it holds in front of each round.
        { "let f () =\n    let mut n = 0\n    for i in 1 .. 9 do\n        invariant n == i - 1\n"
          "        n <- n + 1\n    n\n",
          "invariant, invariant, invariant, overflow" },
        { "let f () =\n    let mut n = 0\n    for i in 1 .. 9 do\n        invariant n == i\n"
          "        n <- n + 1\n    n\n",
          "invariant!, invariant, invariant, overflow" },
        { "let f () =\n    let mut n = 0\n    for i in 1 .. 9 do\n        invariant n == i - 1\n"
          "        n <- n + 2\n    n\n",
          "invariant, invariant, invariant!, overflow" },
        // One that does not name the element also holds behind the last round.
        { "let f (xs: list<i64>) =\n    let mut n = 1\n    for x in xs do\n        invariant n > 0\n"
          "        n <- max n x\n    100 / n\n",
          "invariant, invariant, invariant, invariant, invariant, overflow, divisionByZero" },
        { "let f (xs: list<i64>) =\n    let mut n = 1\n    for x in xs do\n        invariant n > 0\n"
          "        n <- min n x\n    100 / n\n",
          "invariant, invariant, invariant!, invariant, invariant!, overflow, divisionByZero" },
        { "let f (xs: list<i64>) =\n    let mut n = 0\n    for x in xs do\n        invariant n > 0\n"
          "        n <- max n x\n    100 / n\n",
          "invariant!, invariant, invariant, invariant!, invariant, overflow, divisionByZero" },
        // Not behind a `break`.
        { "let f (xs: list<i64>) =\n    let mut n = 1\n    for x in xs do\n        invariant n > 0\n"
          "        n <- 0\n        if x > 0 then break\n        n <- 1\n    100 / n\n",
          "invariant, invariant, invariant, overflow, divisionByZero!" },
    }));
    CAPTURE(source);
    CHECK(verdictsOn(source) == verdicts);
}

TEST_CASE("verifier.conditions_on_elements")
{
    auto const [source, verdicts] = GENERATE(values<Row>({
        // An element that is read fulfils what holds for all of them, if there is one at that place.
        { "let f (xs: list<(i64 where self > 0)>) = if xs != [] then 100 / xs[0] else 0\n",
          "overflow, divisionByZero, index" },
        { "let f (xs: list<(i64 where self >= 0)>) = if xs != [] then 100 / xs[0] else 0\n",
          "overflow, divisionByZero!, index" },
        { "let f (xs: list<(i64 where self > 0)>) (ys: list<i64>) = if ys != [] then 100 / ys[0] else 0\n",
          "overflow, divisionByZero!, index" },
        { "let f (xs: list<(i64 where self > 0)>) = 100 / xs[0]\n", "overflow, divisionByZero, index!" },
        { "let f (xs: list<(i64 where self > 0)>) (i: i64) = i >= length xs || 100 / xs[i] > 1\n",
          "overflow, divisionByZero, index!" },
        // In a condition, nothing has looked at the index.
        { "let f (xs: list<(i64 where self > 0)>) (i: i64): i64\n    requires xs[i] > 0\n  = i\n"
          "let g (xs: list<(i64 where self > 0)>) (i: i64) = if i >= 0 && i < length xs then f xs i else 0\n",
          "requires, index!, requires" },
        { "let f (xs: list<(i64 where self > 0)>) (i: i64): i64\n    requires xs[i] > 0\n  = i\n"
          "let g (xs: list<(i64 where self > 0)>) (i: i64) = if i >= 0 && i <= length xs then f xs i else "
          "0\n",
          "requires, index!, requires!" },
        // A caller makes sure of each element.
        { "let f (xs: list<(i64 where self > 0)>) = xs\nlet g (n: i64) = f [1; 2]\n", "requires" },
        { "let f (xs: list<(i64 where self > 0)>) = xs\nlet g (n: i64) = f [1; 0]\n", "requires!" },
        { "let f (xs: list<(i64 where self > 0)>) = xs\nlet g (n: i64) = f []\n", "requires" },
        { "let f (xs: list<(i64 where self > 0)>) = xs\nlet g (xs: list<i64>) = if xs == [] then f xs else "
          "[]\n",
          "requires" },
        { "let f (xs: list<(i64 where self > 0)>) = xs\nlet g (xs: list<i64>) = if xs != [] then f xs else "
          "[]\n",
          "requires!" },
        { "let f (xs: list<(i64 where self > 0)>) = xs\nlet g (n: i64) = if n > 0 then f [1; n] else []\n",
          "requires" },
        { "let f (xs: list<(i64 where self > 0)>) = xs\nlet g (n: i64) = if n > -1 then f [1; n] else []\n",
          "requires!" },
        { "let f (xs: list<(i64 where self > 0)>) = xs\nlet g (c: bool) = f (if c then [1] else [2; 3])\n",
          "requires" },
        { "let f (xs: list<(i64 where self > 0)>) = xs\nlet g (c: bool) = f (if c then [1] else [2; 0])\n",
          "requires!" },
        // Another condition says something else.
        { "let f (xs: list<(i64 where self > 0)>) = xs\nlet g (xs: list<(i64 where self > 0)>) = f xs\n",
          "requires" },
        { "let f (xs: list<(i64 where self > 1)>) = xs\nlet g (xs: list<(i64 where self > 0)>) = f xs\n",
          "requires!" },
        // Longer lists
        { "let f (xs: list<(i64 where self > 0)>) = xs\nlet g (xs: list<(i64 where self > 0)>) = f (5 :: "
          "xs)\n",
          "requires" },
        { "let f (xs: list<(i64 where self > 0)>) = xs\nlet g (xs: list<(i64 where self > 0)>) = f (0 :: "
          "xs)\n",
          "requires!" },
        { "let f (xs: list<(i64 where self > 0)>) = xs\nlet g (xs: list<i64>) = f (5 :: xs)\n", "requires!" },
        { "let f (xs: list<(i64 where self > 0)>) = xs\nlet g (xs: list<(i64 where self > 0)>) = f (xs @ "
          "[1])\n",
          "requires" },
        { "let f (xs: list<(i64 where self > 0)>) = xs\nlet g (xs: list<(i64 where self > 0)>) = f (xs @ "
          "[0])\n",
          "requires!" },
        // Loops and patterns
        { "let f (xs: list<(i64 where self > 0)>) =\n    for x in xs do ignore (100 / x)\n",
          "overflow, divisionByZero" },
        { "let f (xs: list<(i64 where self >= 0)>) =\n    for x in xs do ignore (100 / x)\n",
          "overflow, divisionByZero!" },
        { "let f (xs: list<(i64 where self > 0)>) (ys: list<i64>) =\n    for x in ys do ignore (100 / x)\n",
          "overflow, divisionByZero!" },
        { "let f (xs: list<(i64 where self > 0)>) =\n    for x in xs do\n        invariant x > 0\n        "
          "()\n",
          "invariant, invariant, invariant" },
        { "let f (xs: list<(i64 where self > 0)>) =\n    for x in xs do\n        invariant x > 1\n        "
          "()\n",
          "invariant!, invariant, invariant!" },
        { "let rec f (xs: list<(i64 where self > 0)>): i64 =\n    match xs with\n    | [] -> 0\n"
          "    | x :: rest -> 100 / x % 7 + f rest % 7\n",
          "requires, overflow, divisionByZero, overflow, divisionByZero, divisionByZero" },
        { "let rec f (xs: list<(i64 where self >= 0)>): i64 =\n    match xs with\n    | [] -> 0\n"
          "    | x :: rest -> 100 / x % 7 + f rest % 7\n",
          "requires, overflow, divisionByZero, overflow, divisionByZero!, divisionByZero" },
        { "let f (xs: list<(i64 where self > 0)>) = xs\nlet g (ys: list<i64>) =\n    match ys with\n"
          "    | [] -> []\n    | _ :: rest -> f rest\n",
          "requires!" },
        { "let f (xs: list<(i64 where self > 0)>) = xs\nlet g (ys: list<(i64 where self > 0)>) =\n"
          "    match ys with\n    | _ :: _ :: rest -> f rest\n    | _ -> []\n",
          "requires" },
        // From the parts of a list to the whole one
        { "let all (xs: list<i64>): list<i64>\n    ensures forall (_ > 0) result\n  =\n    match xs with\n"
          "    | x :: rest when x > 0 && forall (_ > 0) rest -> xs\n    | _ -> []\n",
          "ensures" },
        { "let all (xs: list<i64>): list<i64>\n    ensures forall (_ > 0) result\n  =\n    match xs with\n"
          "    | x :: rest when forall (_ > 0) rest -> xs\n    | _ -> []\n",
          "ensures!" },
        // A program can write it itself, and look first.
        { "let f (xs: list<i64>): i64\n    requires forall (fun x -> x > 0) xs\n"
          "  = if xs != [] then 100 / xs[0] else 0\n",
          "overflow, divisionByZero, index" },
        { "let f (xs: list<i64>) = if (xs |> forall (_ > 0)) && xs != [] then 100 / xs[0] else 0\n",
          "overflow, divisionByZero, index" },
        { "let f (xs: list<i64>) = if not (forall (_ > 0) xs) && xs != [] then 100 / xs[0] else 0\n",
          "overflow, divisionByZero!, index" },
        { "let f (xs: list<(i64 where self > 0)>) = xs\n"
          "let g (xs: list<i64>) = if forall (fun other -> other > 0) xs then f xs else []\n",
          "requires" },
        // Another function with this name says nothing.
        { "let forall (isWanted: i64 -> bool) (xs: list<i64>): bool = true\n"
          "let f (xs: list<i64>): i64\n    requires forall (fun x -> x > 0) xs\n"
          "  = if xs != [] then 100 / xs[0] else 0\n",
          "overflow, divisionByZero!, index" },
        { "let forall (isWanted: i64 -> bool) (xs: list<i64>): bool = true\n"
          "let f (xs: list<(i64 where self > 0)>) = if xs != [] then 100 / xs[0] else 0\n",
          "overflow, divisionByZero, index" },
        // What a condition takes from around it
        { "let f (n: i64) (xs: list<(i64 where self > n)>) =\n    if xs != [] && n > 0 then 100 / xs[0] else "
          "0\n",
          "overflow, divisionByZero, index" },
        { "let f (n: i64) (m: i64) (xs: list<(i64 where self > n)>) =\n"
          "    if xs != [] && m > 0 then 100 / xs[0] else 0\n",
          "overflow, divisionByZero!, index" },
        { "let f (n: i64) (xs: list<(i64 where self > n)>) = xs\nlet g (n: i64) (xs: list<(i64 where self > "
          "n)>) = "
          "f n xs\n",
          "requires" },
        { "let f (n: i64) (xs: list<(i64 where self > n)>) = xs\nlet g (n: i64) (xs: list<(i64 where self > "
          "n)>) = "
          "f (n / 2) xs\n",
          "requires!, overflow, divisionByZero" },
        // It has changed since.
        { "let f (n: i64) =\n    let mut low = 1\n    let known = low\n    let xs: list<(i64 where self >= "
          "known)> = [1; 2]\n"
          "    low <- 5\n    assert forall (fun x -> x >= known) xs\n    let now = low\n"
          "    assert forall (fun x -> x >= now) xs\n    xs\n",
          "ensures, assert, assert!" },
        { "let mut low = 1\nlet f (xs: list<i64>): i64\n    requires forall (fun x -> x > low) xs\n  = 1\n"
          "let g (xs: list<i64>) = if forall (fun x -> x > low) xs then f xs else 0\n",
          "requires!" },
        { "let next (n: i64): i64 = if n > 5 then n else 0\nlet f (xs: list<(i64 where self > next self)>) = "
          "xs\n"
          "let g (xs: list<(i64 where self > next self)>) = f xs\n",
          "requires" },
        // Nobody knows what this gives, and it can be another number for each element.
        { "let rec some (n: i64): i64 = if n > 5 then some (n - 1) else 0\n"
          "let f (xs: list<(i64 where self > some self)>) = xs\n"
          "let g (xs: list<(i64 where self > some self)>) = f xs\n",
          "overflow, requires!" },
        // Variables
        { "let f (n: i64) =\n    let mut xs: list<(i64 where self > 0)> = [1]\n    xs <- [2; 3]\n    xs <- "
          "[n]\n    xs\n",
          "ensures, where, where!" },
        { "let f (ys: list<(i64 where self > 0)>) (zs: list<i64>) =\n    let mut xs = ys\n    xs <- zs\n"
          "    if xs != [] then 100 / xs[0] else 0\n",
          "overflow, divisionByZero!, index" },
        { "let f (n: i64) =\n    let mut xs: list<(i64 where self > 0)> = []\n    for i in 1 .. n do xs <- i "
          ":: xs\n"
          "    for x in xs do ignore (100 / x)\n",
          "ensures, where, overflow, divisionByZero" },
        { "let f (n: i64) =\n    let mut xs: list<(i64 where self > 0)> = []\n    for i in 0 .. n do xs <- i "
          ":: xs\n"
          "    for x in xs do ignore (100 / x)\n",
          "ensures, where!, overflow, divisionByZero" },
        { "let f (n: i64) =\n    let mut xs: list<i64> = [1]\n    for i in 0 .. n do xs <- i :: xs\n"
          "    for x in xs do ignore (100 / x)\n",
          "overflow, divisionByZero!" },
        { "let mut xs: list<(i64 where self > 0)> = [1]\nlet f () = if xs != [] then 100 / xs[0] else 0\n",
          "overflow, divisionByZero, index!, ensures" },
        // Results
        { "let f (n: i64): list<(i64 where self > 0)> = [n]\n", "ensures!" },
        { "let f (n: i64): list<(i64 where self > 0)> = [1]\nlet g () =\n    for x in f 1 do ignore (100 / "
          "x)\n",
          "ensures, overflow, divisionByZero" },
        { "let f (n: i64): list<(i64 where self < 9)> = [1]\nlet g () =\n    for x in f 1 do ignore (100 / "
          "x)\n",
          "ensures, overflow, divisionByZero!" },
        // Lists in lists
        { "let f (rows: list<list<(i64 where self > 0)>>) =\n    for row in rows do\n        for x in row do "
          "ignore (100 / x)\n",
          "overflow, divisionByZero" },
        { "let f (rows: list<list<(i64 where self >= 0)>>) =\n    for row in rows do\n        for x in row "
          "do ignore (100 / x)\n",
          "overflow, divisionByZero!" },
        { "let f (row: list<(i64 where self > 0)>) = row\nlet g (rows: list<list<(i64 where self > 0)>>) =\n"
          "    for row in rows do ignore (f row)\n",
          "requires" },
        { "let f (row: list<(i64 where self > 1)>) = row\nlet g (rows: list<list<(i64 where self > 0)>>) =\n"
          "    for row in rows do ignore (f row)\n",
          "requires!" },
        { "let f (rows: list<list<(i64 where self > 0)>>) = rows\nlet g () = f [[1]; []; [2; 3]]\n",
          "requires" },
        { "let f (rows: list<list<(i64 where self > 0)>>) = rows\nlet g () = f [[1]; []; [2; 0]]\n",
          "requires!" },
        { "let f (rows: list<(list<i64> where self != [])>) =\n    for row in rows do ignore row[0]\n",
          "index" },
        { "let f (rows: list<(list<i64> where self == [])>) =\n    for row in rows do ignore row[0]\n",
          "index!" },
        // The names of both conditions are different values.
        { "let f (xs: list<i64>): bool\n    requires forall (fun x -> forall (fun y -> x <= y) xs) xs\n  = "
          "true\n"
          "let g () = f [1; 1]\n",
          "requires" },
        { "let f (xs: list<i64>): bool\n    requires forall (fun x -> forall (fun y -> x <= y) xs) xs\n  = "
          "true\n"
          "let g () = f [1; 2]\n",
          "requires!" },
        // A list that is made in a condition is another one for each element, so nothing is known about it.
        { "let f (xs: list<i64>) (n: i64): bool\n    requires forall (fun x -> forall (fun y -> y <= n) [x; "
          "1]) xs\n"
          "  = xs == [] || xs[0] <= n\nlet g () = f [1; 2] 2 && f [1; 2] 1\n",
          "requires!, requires!, index" },
        // What is computed for each element belongs to that one.
        { "let rec some (n: i64): i64 = if n > 5 then some (n - 1) else 0\n"
          "let f (rows: list<list<i64>>): i64\n"
          "    requires forall (fun row -> (let k = some (length row) in forall (fun x -> x > k) row)) "
          "rows\n  = 1\n"
          "let g (rows: list<list<i64>>) =\n"
          "    if forall (fun row -> (let k = some (length row) in forall (fun x -> x > k) row)) rows then f "
          "rows "
          "else 0\n",
          "overflow, requires!" },
        // Lists whose elements name those of each other do not go on for ever.
        { "let f (xs: list<i64>) (ys: list<i64>): i64\n    requires forall (fun x -> ys[x] >= 0) xs\n"
          "    requires forall (fun y -> xs[y] >= 0) ys\n  = if length xs > 0 && length ys > xs[0] then "
          "ys[xs[0]] else 0\n",
          "index!, index!, index, index!, index" },
        // Records and unions
        { "type R = { d: i64 }\nlet f (rs: list<(R where self.d > 0)>) =\n    for r in rs do ignore (100 / "
          "r.d)\n",
          "overflow, divisionByZero" },
        { "type R = { d: i64; e: i64 }\nlet f (rs: list<(R where self.d > 0)>) =\n    for r in rs do ignore "
          "(100 / r.e)\n",
          "overflow, divisionByZero!" },
        { "type R = { xs: list<(i64 where self > 0)> }\nlet f (r: R) =\n    for x in r.xs do ignore (100 / "
          "x)\n",
          "overflow, divisionByZero" },
        { "type R = { xs: list<(i64 where self > 0)>; ys: list<i64> }\nlet f (r: R) =\n    for x in r.ys do "
          "ignore (100 / x)\n",
          "overflow, divisionByZero!" },
        { "type R = { xs: list<(i64 where self > 0)> }\nlet f () = { xs = [1; 2] }\n", "where" },
        { "type R = { xs: list<(i64 where self > 0)> }\nlet f () = { xs = [1; 0] }\n", "where!" },
        { "type Few = list<(i64 where self > 0)> where self != []\nlet f () = Few [1]\nlet g () = Few [0]\n",
          "where, where!" },
        // A number that does not fit is in no list, so it proves nothing elsewhere.
        { "let f (c: bool) (n: u8) =\n    let mut k: u8 = 0\n"
          "    if c then\n        if forall (_ < 9) [255 + n + 1] then k <- 1\n    assert n > 0\n    k\n",
          "overflow!, overflow!, assert!" },
    }));
    CAPTURE(source);
    CHECK(verdictsOn(source) == verdicts);
}

TEST_CASE("verifier.threads_and_locks")
{
    auto const [source, verdicts] = GENERATE(values<Row>({
        { "let small: list<(i64 where self < 100)> = [1; 2]\nlet more = small |> Thread.map (fun n -> n + "
          "1)\nassert length more == length small\n",
          "ensures, overflow, assert" },
        { "let f (xs: list<i64>): list<i64> = xs |> Thread.map (fun n -> n + 1)\n", "overflow!" },
        { "type Count = i64 where self >= 0\nlet total: Lock<Count> = Lock.make (Count 0)\nLock.change total "
          "(fun "
          "(n: mut Count) -> n <- Count (n - 1))\n",
          "where, overflow, where!" },
    }));
    CAPTURE(source);
    CHECK(verdictsOn(source) == verdicts);
}

TEST_CASE("verifier.variables_of_a_script")
{
    auto const [source, verdicts] = GENERATE(values<Row>({
        // Nobody but these statements changes the variable.
        { "let mut n = 0\nn <- n + 1\nassert n == 1\n", "overflow, assert" },
        { "let mut n = 3\nwhile n > 0 do\n    n <- n - 1\nassert n == 0\n", "overflow, assert!" },
        { "let mut n = 3\nlet f (): i64 = n\nn <- n + 1\nassert n == 4\n", "overflow, assert" },
        { "let mut n = 3\nif n > 5 then n <- 1\nassert n == 3\n", "assert" },
        { "let mut n = 3\nif length [n] > 5 then n <- 1 else n <- 2\nassert n < 3 && n > 0\n", "assert" },
        { "let mut n = 3\nwhile n > 0 do\n    invariant n >= 0\n    n <- n - 1\nassert n == 0\n",
          "invariant, invariant, overflow, assert" },
        // A function does.
        { "let mut n = 3\nlet f (): unit = n <- 9223372036854775807\nf ()\nn <- n + 1\n", "overflow!" },
        { "let mut n = 3\nlet f = fun () -> n <- 9223372036854775807\nf ()\nn <- n + 1\n", "overflow!" },
        { "let mut n = 3\n[1] |> each (fun x -> n <- 9223372036854775807)\nn <- n + 1\n", "overflow!" },
        // What runs later sees what the variable is then.
        { "let mut n = 3\nlet f = fun () -> 100 / n\nn <- 0\nignore (f ())\n", "overflow, divisionByZero!" },
        { "let mut n = 3\nlet l = lazy (100 / n)\nn <- 0\nignore (force l)\n", "overflow, divisionByZero!" },
        { "let mut n = 3\nlet f (): i64 = 100 / n\nn <- 0\nignore (f ())\n", "overflow, divisionByZero!" },
        // A `fun` that is called on the spot
        { "let x = 5 |> (_ + 1)\nassert x == 6\n", "overflow, assert" },
        { "let x = 3 |> (_ * _)\nassert x == 9\n", "overflow, assert" },
        { "let f (n: i64): i64 = n |> (fun x -> x + 1)\n", "overflow!" },
        { "let f (n: i64): i64 = n |> (fun (x: i64 where x > 0) -> 100 / x)\n",
          "requires!, overflow, divisionByZero" },
    }));
    CAPTURE(source);
    CHECK(verdictsOn(source) == verdicts);
}

TEST_CASE("verifier.lengths_have_a_limit")
{
    auto const [source, verdicts] = GENERATE(values<Row>({
        { "let f (xs: list<i64>): i64 = length xs + 1\n", "overflow" },
        { "let f (xs: list<i64>) (ys: list<i64>): i64 = length xs + length ys\n", "overflow" },
        { "let f (xs: list<i64>): i64 = length xs * 2\n", "overflow" },
        { "let f (xs: list<i64>) (n: i64): i64 = length xs + n\n", "overflow!" },
        { "let f (s: str): i64 = byte_length s + codepoint_length s + grapheme_length s\n",
          "overflow, overflow" },
        { "let f (s: str): unit = assert byte_length s >= 0\n", "assert" },
        { "let f (s: str): unit = assert byte_length s == codepoint_length s\n", "assert!" },
        { "let f (b: Buffer<i64>): i64 = Buffer.length b - 1\n", "overflow" },
        { "let f (b: Buffer<i64>): unit = assert Buffer.length b == Buffer.length b\n", "assert" },
        // A change can make it another one.
        { "let f (b: mut Buffer<i64>): unit =\n    let n = Buffer.length b\n    Buffer.append (mut b) 1\n"
          "    assert Buffer.length b == n\n",
          "assert!" },
        { "let g (b: mut Buffer<i64>): unit = Buffer.append (mut b) 1\n"
          "let f (b: mut Buffer<i64>): unit =\n    let n = Buffer.length b\n    g (mut b)\n"
          "    assert Buffer.length b == n\n",
          "assert!" },
        { "let f (b: mut Buffer<i64>): unit =\n    let n = Buffer.length b\n"
          "    for i in 1 .. 3 do Buffer.append (mut b) i\n    assert Buffer.length b == n\n",
          "assert!" },
        // Where nothing of that length was made, nobody knows more of the number.
        { "let f (n: i64): i64\n    requires n > 0\n  = if n < 9 then length (range 1 n) else n + 1\n",
          "overflow!" },
        { "let f (n: i64): i64\n    requires n > 0 && length (range 1 n) == n\n  = n + 1\n", "overflow!" },
    }));
    CAPTURE(source);
    CHECK(verdictsOn(source) == verdicts);
}

TEST_CASE("verifier.types_that_depend_on_values")
{
    auto const [source, verdicts] = GENERATE(values<Row>({
        // The value is looked at where the type is written with its own.
        { "type Below<'n: i64> = i64 where self >= 0 && self < 'n\nlet f (): Below<3> = Below 2\n",
          "ensures" },
        { "type Below<'n: i64> = i64 where self >= 0 && self < 'n\nlet f (): Below<3> = Below 3\n",
          "ensures!" },
        { "type Below<'n: i64> = i64 where self >= 0 && self < 'n\nlet f (b: Below<3>): Below<5> = b\n",
          "ensures" },
        { "type Below<'n: i64> = i64 where self >= 0 && self < 'n\nlet f (b: Below<5>): Below<3> = b\n",
          "ensures!" },
        { "type Below<'n: i64> = i64 where self >= 0 && self < 'n\nlet f (b: Below<3>): i64 = 100 / (3 - "
          "b)\n",
          "overflow, divisionByZero, overflow" },
        { "type Below<'n: i64> = i64 where self >= 0 && self < 'n\nlet f (b: Below<4>): i64 = 100 / (3 - "
          "b)\n",
          "overflow, divisionByZero!, overflow" },
        { "type Below<'n: i64> = i64 where self >= 0 && self < 'n\nlet f (b: Below<5>): i64 = i64 b\nlet g "
          "(): i64 = f (Below 5)\n",
          "requires!" },
        { "type Below<'n: i64> = i64 where self >= 0 && self < 'n\nlet f () =\n    let b: Below<3> = Below "
          "3\n    b\n",
          "ensures!" },
        // One that says nothing of its value says nothing about itself.
        { "type Below<'n: i64> = i64 where self >= 0 && self < 'n\nlet f (n: i64) =\n    let b = Below n\n   "
          " b\n",
          "" },
        // It can be another parameter, or be computed.
        { "type Below<'n: i64> = i64 where self >= 0 && self < 'n\nlet f (n: i64) (b: Below<n>): i64 = 100 / "
          "(n - b)\n",
          "overflow, divisionByZero, overflow" },
        { "type Below<'n: i64> = i64 where self >= 0 && self < 'n\nlet f (xs: list<i64>) (b: Below<(length "
          "xs)>): i64 = xs[b]\n",
          "index" },
        { "type Below<'n: i64> = i64 where self >= 0 && self < 'n\nlet f (xs: list<i64>) (b: Below<(length "
          "xs + 1)>): i64 = xs[b]\n",
          "overflow, index!" },
        // A type gives its value by an equation.
        { "type Below<'n: i64> = i64 where self >= 0 && self < 'n\ntype Vec<'a, 'n: i64> = list<'a> where "
          "length self == 'n\nlet f (xs: Vec<str, 'n>) (b: Below<'n>): str = xs[b]\n",
          "index" },
        { "type Below<'n: i64> = i64 where self >= 0 && self < 'n\ntype Vec<'a, 'n: i64> = list<'a> where "
          "length self == 'n\nlet f (xs: Vec<str, 'n>) (b: Below<('n + 1)>): str = xs[b]\n",
          "overflow, index!" },
        { "type Vec<'a, 'n: i64> = list<'a> where length self == 'n\nlet f (xs: Vec<i64, 'n>) (ys: Vec<i64, "
          "'n>): unit = assert length xs == length ys\n",
          "assert" },
        { "type Vec<'a, 'n: i64> = list<'a> where length self == 'n\nlet f (xs: Vec<i64, 'n>) (ys: Vec<i64, "
          "'m>): unit = assert length xs == length ys\n",
          "assert!" },
        { "type Vec<'a, 'n: i64> = list<'a> where length self == 'n\nlet f (xs: Vec<i64, 'n>): Vec<i64, 'n> "
          "= xs\n",
          "ensures" },
        { "type Vec<'a, 'n: i64> = list<'a> where length self == 'n\nlet f (xs: Vec<i64, 'n>): Vec<i64, ('n "
          "+ 1)> = Vec (0 :: xs)\n",
          "overflow, ensures" },
        { "type Vec<'a, 'n: i64> = list<'a> where length self == 'n\nlet f (xs: Vec<i64, 'n>): Vec<i64, 'n> "
          "= Vec (0 :: xs)\n",
          "ensures!" },
        { "type Vec<'a, 'n: bigint> = list<'a> where length self == 'n\nlet f (xs: Vec<i64, 'n>): Vec<i64, "
          "'n> = xs\n",
          "ensures" },
        // In a record, all of it is looked at at once.
        { "type In<'n: i64> = { at: i64 where self >= 0 && self < 'n; of: str }\nlet f (): In<3> = { at = 2; "
          "of = \"x\" }\n",
          "ensures" },
        { "type In<'n: i64> = { at: i64 where self >= 0 && self < 'n; of: str }\nlet f (): In<3> = { at = 3; "
          "of = \"x\" }\n",
          "ensures!" },
        { "type In<'n: i64> = { at: i64 where self >= 0 && self < 'n; of: str }\nlet f (x: In<3>): i64 = 100 "
          "/ (3 - x.at)\n",
          "overflow, divisionByZero, overflow" },
        // As a part of other types
        { "type Below<'n: i64> = i64 where self >= 0 && self < 'n\nlet f (bs: list<Below<3>>): i64 =\n    "
          "match bs with\n    | b :: _ -> 100 / (3 - b)\n    | [] -> 0\n",
          "overflow, divisionByZero, overflow" },
        { "type Below<'n: i64> = i64 where self >= 0 && self < 'n\ntype R = { b: Below<3> }\nlet f () = { b "
          "= Below 3 }\n",
          "where!" },
        { "type Below<'n: i64> = i64 where self >= 0 && self < 'n\ntype R = { b: Below<3> }\nlet f (r: R): "
          "i64 = 100 / (3 - r.b)\n",
          "overflow, divisionByZero, overflow" },
    }));
    CAPTURE(source);
    CHECK(verdictsOn(source) == verdicts);
}

TEST_CASE("verifier.conditions_of_function_types")
{
    auto const [source, verdicts] = GENERATE(values<Row>({
        { "let f (g: (i: i64 where i > 0) -> i64) (n: i64): i64 = if n > 0 then g n else 0\n", "where" },
        { "let f (g: (i: i64 where i > 0) -> i64) (n: i64): i64 = g n\n", "where!" },
        { "let f (g: (i64 where self > 0) -> i64) (n: i64): i64 = if n > 0 then g n else 0\n", "where" },
        // Whoever gives a function can rely on it.
        { "let f (g: (i: i64 where i > 0) -> i64) (n: i64): i64 = if n > 0 then g n else 0\nlet h () = f "
          "(fun x -> 100 / x) 5\n",
          "where, overflow, divisionByZero!" },
        { "let f (g: (i: i64 where i > 0) -> i64) (n: i64): i64 = if n > 0 then g n else 0\nlet h () = f "
          "(fun (x: i64 where x > 0) -> 100 / x) 5\n",
          "where, requires, overflow, divisionByZero" },
        { "let f (g: (i: i64 where i > 0) -> i64) (n: i64): i64 = if n > 0 then g n else 0\nlet h () = f "
          "(fun (x: i64 where x >= 0) -> x) 5\n",
          "where, requires" },
        { "let f (g: (i: i64 where i > 0) -> i64) (n: i64): i64 = if n > 0 then g n else 0\nlet h () = f "
          "(fun (x: i64 where x > 1) -> x) 5\n",
          "where, requires!" },
        { "let f (g: (i: i64 where i > 0) -> i64) (n: i64): i64 = if n > 0 then g n else 0\nlet part (x: i64 "
          "where x != 0): i64 = 100 / x\nlet h () = f part 5\n",
          "where, requires, overflow, divisionByZero" },
        { "let f (g: (i: i64 where i > 0) -> i64) (n: i64): i64 = if n > 0 then g n else 0\nlet part (x: i64 "
          "where x > 1): i64 = 100 / x\nlet h () = f part 5\n",
          "where, requires!, overflow, divisionByZero" },
        // If the function is passed on, nobody knows what it gets there.
        { "let f (g: (i: i64 where i > 0) -> i64) (n: i64): i64 = g |> (fun k -> k n)\n", "where!" },
        { "let f (g: (i: i64 where i > 0) -> i64): list<i64> = map g [1]\n", "where" },
        { "let f (g: (i: i64 where i > 0) -> i64): list<i64> = map g [0]\n", "where!" },
        // Several parameters
        { "let f (g: (a: i64) -> (b: i64 where b > a) -> i64): i64 = g 1 2\n", "where" },
        { "let f (g: (a: i64) -> (b: i64 where b > a) -> i64): i64 = g 2 2\n", "where!" },
    }));
    CAPTURE(source);
    CHECK(verdictsOn(source) == verdicts);
}

TEST_CASE("verifier.conditions_inside_of_types")
{
    auto const [source, verdicts] = GENERATE(values<Row>({
        { "let f (): option<(i64 where self > 0)> = Some 1\n", "ensures" },
        { "let f (): option<(i64 where self > 0)> = Some 0\n", "ensures!" },
        { "let f (): option<(i64 where self > 0)> = None\n", "ensures" },
        { "let f (o: option<(i64 where self > 0)>): i64 =\n    match o with\n    | Some n -> 100 / n\n    | "
          "None -> 0\n",
          "overflow, divisionByZero" },
        { "let f (o: option<(i64 where self >= 0)>): i64 =\n    match o with\n    | Some n -> 100 / n\n    | "
          "None -> 0\n",
          "overflow, divisionByZero!" },
        { "let f (o: option<(i64 where self > 0)>) = o\nlet g () = f (Some 0)\n", "requires!" },
        { "let f (r: result<(i64 where self > 0), i64>): i64 =\n    match r with\n    | Ok n -> 100 / n\n    "
          "| Error n -> 100 / n\n",
          "overflow, divisionByZero, overflow, divisionByZero!" },
        { "let f (r: result<i64, (i64 where self > 0)>): i64 =\n    match r with\n    | Ok _ -> 0\n    | "
          "Error n -> 100 / n\n",
          "overflow, divisionByZero" },
        { "let f (t: (i64, (i64 where self > 0))): i64 =\n    let (_, n) = t\n    100 / n\n",
          "overflow, divisionByZero" },
        { "let f (t: (i64, (i64 where self > 0))): i64 =\n    let (n, _) = t\n    100 / n\n",
          "overflow, divisionByZero!" },
        { "let f (): (i64, (i64 where self > 0)) = (0, 1)\n", "ensures" },
        { "let f (): (i64, (i64 where self > 0)) = (1, 0)\n", "ensures!" },
        // Several levels
        { "let f (o: option<(str, (i64 where self > 0))>): i64 =\n    match o with\n    | Some (_, n) -> 100 "
          "/ n\n    | None -> 0\n",
          "overflow, divisionByZero" },
        { "let f (): list<option<(i64 where self > 0)>> = [None; Some 1]\n", "ensures" },
        { "let f (): list<option<(i64 where self > 0)>> = [None; Some 0]\n", "ensures!" },
        { "let f (): option<list<(i64 where self > 0)>> = Some [1; 0]\n", "ensures!" },
        { "type R = { o: option<(i64 where self > 0)> }\nlet f () = { o = Some 0 }\n", "where!" },
        { "type R = { o: option<(i64 where self > 0)> }\nlet f (r: R): i64 =\n    match r.o with\n    | Some "
          "n -> 100 / n\n    | None -> 0\n",
          "overflow, divisionByZero" },
    }));
    CAPTURE(source);
    CHECK(verdictsOn(source) == verdicts);
}

TEST_CASE("verifier.types_with_a_condition")
{
    auto const [source, verdicts] = GENERATE(values<Row>({
        // Who makes a value has to make sure of the condition.
        { "type P = i64 where self > 0\nlet f () = P 1\n", "where" },
        { "type P = i64 where self > 0\nlet f () = P 0\n", "where!" },
        { "type P = i64 where self > 0\nlet f (n: i64) = if n > 0 then P n else P 1\n", "where, where" },
        { "type P = i64 where self > 0\nlet f (n: i64) = if n > -1 then P n else P 1\n", "where!, where" },
        { "type P = i64 where self > 0\nlet f (n: i64) = tryP n\n", "" },
        // Who gets one knows it.
        { "type P = i64 where self > 0\nlet f (p: P): i64 = 100 / p\n", "overflow, divisionByZero" },
        { "type P = i64 where self >= 0\nlet f (p: P): i64 = 100 / p\n", "overflow, divisionByZero!" },
        { "type P = i64 where self > 0\nlet f (): P = P 1\nlet g () = 100 / f ()\n",
          "where, overflow, divisionByZero" },
        // Also one that is a part of something else.
        { "type P = i64 where self > 0\ntype B<'a> = { x: 'a }\nlet f (b: B<P>): i64 = 100 / b.x\n",
          "overflow, divisionByZero" },
        { "type P = i64 where self >= 0\ntype B<'a> = { x: 'a }\nlet f (b: B<P>): i64 = 100 / b.x\n",
          "overflow, divisionByZero!" },
        { "type P = i64 where self > 0\ntype B<'a> = { x: 'a }\nlet f (b: B<i64>): i64 = 100 / b.x\n",
          "overflow, divisionByZero!" },
        { "type P = i64 where self > 0\ntype B<'a> = { x: 'a }\nlet f (b: B<P>): i64 =\n    let { x = p } = "
          "b\n"
          "    100 / p\n",
          "overflow, divisionByZero" },
        { "type P = i64 where self > 0\nlet f (o: option<P>): i64 =\n    match o with\n"
          "    | Some p -> 100 / p\n    | None -> 0\n",
          "overflow, divisionByZero" },
        { "type P = i64 where self > 0\nlet f (r: result<i64, P>): i64 =\n    match r with\n"
          "    | Ok p -> 100 / p\n    | Error _ -> 0\n",
          "overflow, divisionByZero!" },
        { "type P = i64 where self > 0\nlet f (r: result<i64, P>): i64 =\n    match r with\n"
          "    | Ok _ -> 0\n    | Error p -> 100 / p\n",
          "overflow, divisionByZero" },
        { "type P = i64 where self > 0\nlet f (t: (i64, P)): i64 =\n    let (n, p) = t\n    n % p\n",
          "divisionByZero" },
        { "type P = i64 where self > 0\nlet f (t: (i64, P)): i64 =\n    let (n, p) = t\n    p % n\n",
          "divisionByZero!" },
        { "type P = i64 where self > 0\nlet f (xs: list<P>): i64 =\n    match xs with\n"
          "    | p :: _ -> 100 / p\n    | [] -> 0\n",
          "overflow, divisionByZero" },
        // Where one alternative is a plain number, the name stands for one.
        { "type P = i64 where self > 0\nlet f (r: result<P, i64>): i64 =\n    match r with\n"
          "    | Ok n | Error n -> 100 / n\n",
          "overflow, divisionByZero!" },
        { "type P = i64 where self > 0\nlet f (o: option<P>): bool =\n    match o with\n"
          "    | Some p when 100 / p > 7 -> true\n    | _ -> false\n",
          "overflow, divisionByZero" },
        { "type P = i64 where self > 0\nlet f (xs: list<P>) =\n    for p in xs do ignore (100 / p)\n",
          "overflow, divisionByZero" },
        { "type P = i64 where self > 0\nlet f (xs: list<P>) = xs |> map (fun p -> 100 / p)\n",
          "overflow, divisionByZero" },
        // The function comes first here, and nothing says yet that it gets more than a number.
        { "type P = i64 where self > 0\nlet f (xs: list<P>) = map (fun p -> 100 / p) xs\n",
          "overflow, divisionByZero!" },
        // That it has a part follows only where the pattern matches.
        { "type P = i64 where self > 0\nlet f (o: option<P>): bool =\n    match o with\n"
          "    | Some _ -> true\n    | None ->\n        assert 1 == 2\n        true\n",
          "assert!" },
        // The condition itself calls what stands in front of the type, with a value that nobody has looked at
        // yet.
        { "let isGood (p: P): bool = 100 / p != 7\ntype P = i64 where isGood self && self != 0\n",
          "overflow, divisionByZero!" },
        { "let isGood (p: P): bool = p != 0 && 100 / p != 7\ntype P = i64 where isGood self\n",
          "overflow, divisionByZero" },
        { "let isGood (o: option<P>): bool =\n    match o with\n    | Some p -> 100 / p != 7\n    | None -> "
          "true\n"
          "type P = i64 where isGood (Some self) && self != 0\n",
          "overflow, divisionByZero!" },
        // In a signature, it belongs to the caller of the function, or to the function.
        { "let f (p: i64 where self > 0): i64 = 100 / p\nlet g () = f 1\n",
          "requires, overflow, divisionByZero" },
        { "let f (p: i64 where p > 0): i64 = 100 / p\nlet g () = f 0\n",
          "requires!, overflow, divisionByZero" },
        { "let f (n: i64): (i64 where self >= n) = n\n", "ensures" },
        { "let f (n: i64): (i64 where self > n) = n\n", "ensures!" },
        { "let f (n: i64) (m: i64): (i64 where self > 0)\n    requires n > 0\n  = m\n", "ensures!" },
        { "let f (n: i64) (m: i64): (i64 where self > 0)\n    requires n > 0\n  = n\n", "ensures" },
        // The value of a definition
        // A `fun` with a name is called like any other function. Of one that is passed on, nobody knows with
        // what it will be called.
        { "let f = fun (p: i64 where self > 0) -> 100 / p\nlet g () = f 1\n",
          "requires, overflow, divisionByZero" },
        { "let f = fun (p: i64 where self > 0) -> 100 / p\nlet g () = f 0\n",
          "requires!, overflow, divisionByZero" },
        { "let g () =\n    let f = fun (p: i64 where self > 0) -> 100 / p\n    f 1\n",
          "requires, overflow, divisionByZero" },
        { "let g () =\n    let f = fun (p: i64 where self > 0) -> 100 / p\n    f 0\n",
          "requires!, overflow, divisionByZero" },
        { "let g () =\n    let f = fun (p: i64 where self > 0) -> 100 / p\n    map f [1]\n",
          "requires!, overflow, divisionByZero" },
        { "let g () = map (fun (p: i64 where self > 0) -> 100 / p) [1]\n",
          "requires, overflow, divisionByZero" },
        { "let g () =\n    let mut f = fun (p: i64 where self > 0) -> 100 / p\n    f 1\n",
          "requires!, overflow, divisionByZero" },
        { "let g () = map (fun (n: i64): (i64 where self >= n) -> n) [1]\n", "ensures" },
        { "let g () = map (fun (n: i64): (i64 where self > n) -> n) [1]\n", "ensures!" },
        { "let x: (i64 where self > 0) = 5\nlet y = 100 / x\n", "ensures, overflow, divisionByZero" },
        { "let x: (i64 where self >= 0) = 0\nlet y = 100 / x\n", "ensures, overflow, divisionByZero!" },
        { "let f (n: i64) =\n    let x: (i64 where self > 0) = n\n    100 / x\n",
          "ensures!, overflow, divisionByZero" },
        // Records and cases
        { "type R = { a: i64; b: i64 } where self.a < self.b\nlet f () = { a = 1; b = 2 }\n", "where" },
        { "type R = { a: i64; b: i64 } where self.a < self.b\nlet f () = { a = 2; b = 1 }\n", "where!" },
        { "type R = { a: i64; b: i64 } where self.a < self.b\nlet f (r: R): bool =\n    assert r.b > r.a\n   "
          " true\n",
          "assert" },
        { "type R = { a: i64; b: i64 } where self.a < self.b\nlet f (r: R) = { r with a = r.b }\n",
          "where!" },
        { "type R = { a: i64; b: i64 } where self.a < self.b\nlet f (r: R) = if r.b < 9 then { r with b = 9 "
          "} else r\n",
          "where" },
        { "type R = { a: i64; b: i64 } where self.a < self.b\nlet f (r: R) = if r.b > 9 then { r with b = 9 "
          "} else r\n",
          "where!" },
        { "type R<'a> = { xs: list<'a> } where length self.xs == 2\nlet f () = { xs = [3; 4] }\n", "where" },
        { "type R<'a> = { xs: list<'a> } where length self.xs == 2\nlet f () = { xs = [3] }\n", "where!" },
        // Conditions of fields and of the parts of cases
        { "type R = { d: i64 where self > 0 }\nlet f () = { d = 1 }\n", "where" },
        { "type R = { d: i64 where self > 0 }\nlet f () = { d = 0 }\n", "where!" },
        { "type R = { d: i64 where self > 0; e: i64 }\nlet f (r: R) = { r with e = 0 }\n", "" },
        { "type R = { d: i64 where self > 0; e: i64 }\nlet f (r: R) = { r with d = r.e }\n", "where!" },
        { "type R = { d: i64 where self > 0 }\nlet f (r: R) = 100 / r.d\n", "overflow, divisionByZero" },
        { "type R = { d: i64 where self >= 0 }\nlet f (r: R) = 100 / r.d\n", "overflow, divisionByZero!" },
        { "type S = | A of (i64 where self > 0) | B of i64\nlet f (s: S) =\n    match s with\n"
          "    | A n -> 100 / n\n    | B _ -> 0\n",
          "overflow, divisionByZero" },
        { "type S = | A of (i64 where self > 0) | B of i64\nlet f (s: S) =\n    match s with\n"
          "    | A _ -> 0\n    | B n -> 100 / n\n",
          "overflow, divisionByZero!" },
        { "type S = | A of (i64 where self > 0) | B of i64\nlet f () = [A 1; B 0]\n", "where" },
        { "type S = | A of (i64 where self > 0) | B of i64\nlet f () = [A 0; B 1]\n", "where!" },
        // Also in a generic type
        { "type G<'a> = { width: i64 where self > 0; cells: list<'a> }\n"
          "let f (g: G<str>): i64 = length g.cells / g.width\n",
          "overflow, divisionByZero" },
        { "type G<'a> = { width: i64 where self >= 0; cells: list<'a> }\n"
          "let f (g: G<str>): i64 = length g.cells / g.width\n",
          "overflow, divisionByZero!" },
        { "type G<'a> = { width: i64 where self > 0; cells: list<'a> }\n"
          "let f () = { width = 1; cells = [\"x\"] }\n",
          "where" },
        { "type G<'a> = { width: i64 where self > 0; cells: list<'a> }\n"
          "let f () = { width = 0; cells = [\"x\"] }\n",
          "where!" },
        { "type G<'a> = { width: i64 where self > 0; cells: list<'a> }\n"
          "let f (g: G<'a>): i64 = 100 / g.width\n",
          "overflow, divisionByZero" },
        { "type S<'a> = | A of (i64 where self > 0) | B of 'a\nlet f (s: S<i64>) =\n    match s with\n"
          "    | A n -> 100 / n\n    | B n -> 100 / n\n",
          "overflow, divisionByZero, overflow, divisionByZero!" },
        { "type S<'a> = | A of (i64 where self > 0) | B of 'a\nlet f () = [A 0; B 1]\n", "where!" },
        // Not in front of the type, since its condition can call that.
        { "let isGood (r: R): bool = 100 / r.d != 7\ntype R = { d: i64 } where isGood self && self.d != 0\n",
          "overflow, divisionByZero!" },
        // A condition can use functions of which the bodies only compute something.
        { "let isSmall (n: i64): bool = n < 10\ntype P = i64 where isSmall self\nlet f () = P 9\n", "where" },
        { "let isSmall (n: i64): bool = n < 10\ntype P = i64 where isSmall self\nlet f () = P 10\n",
          "where!" },
        { "let isSmall (n: i64): bool = n < 10\nlet f (n: i64): i64\n    requires isSmall n\n  = n + 1\n",
          "overflow" },
        { "let isSmall (n: i64): bool = n > 10\nlet f (n: i64): i64\n    requires isSmall n\n  = n + 1\n",
          "overflow!" },
    }));
    CAPTURE(source);
    CHECK(verdictsOn(source) == verdicts);
}

TEST_CASE("verifier.endings")
{
    auto const [source, verdicts] = GENERATE(values<Row>({
        // Recursion
        { "let rec f (n: i64): i64\n    decreases n\n  = if n < 1 then 0 else f (n - 1)\n",
          "decreases, overflow" },
        { "let rec f (n: i64): i64\n    decreases n\n  = if n == 0 then 0 else f (n - 1)\n",
          "decreases!, overflow!" },
        { "let rec f (n: i64): i64\n    decreases n\n  = if n < 1 then 0 else f n\n", "decreases!" },
        { "let rec f (n: i64) (m: i64): i64\n    requires m >= n\n    decreases m - n\n"
          "  = if n == m then 0 else f (n + 1) m\n",
          "requires, decreases, overflow" },
        { "let rec f (n: i64) (m: i64): i64\n    decreases m - n\n  = if n == m then 0 else f (n + 1) m\n",
          "decreases!, overflow!" },
        // Several numbers: the first one that changes counts.
        { "let rec f (a: i64) (b: i64): i64\n    requires a >= 0 && b >= 0\n    decreases (a, b)\n"
          "  = if a == 0 then 0\n    elif b == 0 then f (a - 1) 10\n    else f a (b - 1)\n",
          "requires, requires, decreases, decreases, overflow, overflow" },
        { "let rec f (a: i64) (b: i64): i64\n    requires a >= 0 && b >= 0\n    decreases (b, a)\n"
          "  = if a == 0 then 0\n    elif b == 0 then f (a - 1) 10\n    else f a (b - 1)\n",
          "requires, requires, decreases!, decreases, overflow, overflow" },
        // Functions that call each other
        { "let rec f (n: i64): i64\n    decreases n\n  = if n < 1 then 0 else g (n - 1)\n"
          "and g (n: i64): i64\n    decreases n\n  = if n < 1 then 0 else f (n - 1)\n",
          "decreases, overflow, decreases, overflow" },
        { "let rec f (n: i64): i64\n    decreases n\n  = if n < 1 then 0 else g (n - 1)\n"
          "and g (n: i64): i64\n    decreases n\n  = if n < 1 then 0 else f (n + 1)\n",
          "decreases, overflow, decreases!, overflow!" },
        // Local ones
        { "let f (n: i64) =\n    let rec g (k: i64): i64\n        decreases k\n"
          "      = if k < 1 then 0 else g (k - 1)\n    g n\n",
          "decreases, overflow" },
        { "let f (n: i64) =\n    let rec g (k: i64): i64\n        decreases k\n"
          "      = if k < 1 then 0 else g (k + 1)\n    g n\n",
          "decreases!, overflow!" },
        // Loops
        { "let f (n: i64) =\n    let mut k = n\n    while k > 0 do\n        decreases k\n        k <- k - "
          "1\n    k\n",
          "decreases, overflow" },
        { "let f (n: i64) =\n    let mut k = n\n    while k > 0 do\n        decreases k\n        k <- k + "
          "1\n    k\n",
          "decreases!, overflow!" },
        { "let f (n: i64) =\n    let mut k = n\n    while k != 0 do\n        decreases k\n        k <- k - "
          "1\n    k\n",
          "decreases!, overflow!" },
        { "let f (n: i64) (c: bool) =\n    let mut k = n\n    while k > 0 do\n        decreases k\n"
          "        if c then continue\n        k <- k - 1\n    k\n",
          "decreases!, decreases, overflow" },
    }));
    CAPTURE(source);
    CHECK(verdictsOn(source) == verdicts);
}

TEST_CASE("verifier.whole_programs")
{
    auto& solver = testing::theSolver();
    // These have to stay proven, whatever changes in the questions.
    auto const* const name = GENERATE("docs/contracts.endo",
                                      "docs/verified_search.endo",
                                      "clauses/contracts.endo",
                                      "clauses/requires_a_range.endo",
                                      "clauses/requires_and_decreases.endo",
                                      "clauses/requires_before_a_countdown.endo");
    CAPTURE(name);
    auto const path = std::filesystem::path { ENDO_STRICT_TESTS_DIR } / name;
    auto const source = core::platform::NativeFileSystem::instance().readFile(path);
    REQUIRE(source.has_value());
    auto const lowered = endo::frontend::testing::lowered(*source);
    REQUIRE(lowered.tree.has_value());
    auto const proofs = prove(*lowered.tree, {}, solver);
    REQUIRE(proofs.has_value());
    CHECK(proofs->size() > 3);
    for (auto const& proof: *proofs)
    {
        auto const& mark = lowered.tree->mark(proof.mark.value());
        CAPTURE(toString(mark.kind), mark.range.line);
        // An `assume` is there because nothing proves it.
        CHECK((mark.kind == endo::typedtree::MarkKind::Assume || !isMistake(proof)));
    }
}

TEST_CASE("verifier.the_library")
{
    auto& solver = testing::theSolver();
    auto const trees =
        endo::frontend::lowerLibrary(endo::frontend::builtInLibrary(), endo::frontend::Promises::Checked);
    REQUIRE(trees.has_value());
    for (auto const& tree: *trees)
    {
        CAPTURE(tree.fileName());
        auto const proofs = prove(tree, {}, solver);
        REQUIRE(proofs.has_value());
        // These only pass on what the system says.
        auto const canFail = tree.fileName() != "Connection.endo" && tree.fileName() != "File.endo";
        CHECK(proofs->empty() != canFail);
        for (auto const& proof: *proofs)
        {
            auto const mark = proof.mark ? tree.mark(*proof.mark) : endo::typedtree::Mark {};
            CAPTURE(toString(mark.kind), mark.range.line);
            CHECK_FALSE(isMistake(proof));
        }
        // What the compiled library is made with says nothing that is not proven.
        auto const proven = tableOf(tree, *proofs);
        for (auto const& [mark, state]: tableOfProven(tree))
        {
            CAPTURE(toString(tree.mark(mark).kind), tree.mark(mark).range.line);
            // A function that nothing calls has no question about its `requires`.
            auto const found = proven.find(mark);
            CHECK((found == proven.end() ? tree.mark(mark).kind == endo::typedtree::MarkKind::Requires
                                         : found->second == state));
        }
    }
}

TEST_CASE("verifier.what_a_function_changes")
{
    constexpr auto Add = std::string_view { "let add (n: mut i64) (by: i64): unit\n"
                                            "    requires n >= 0 && n < 100 && by >= 0 && by < 100\n"
                                            "    ensures n == old n + by\n"
                                            "  = n <- n + by\n" };
    auto const [rest, verdicts] = GENERATE(table<std::string_view, std::string_view>({
        // The caller knows the new value.
        { "let f () =\n    let mut x = 1\n    add (mut x) 2\n    100 / (x - 2)\n",
          "requires, overflow, ensures, overflow, divisionByZero, overflow" },
        { "let f () =\n    let mut x = 1\n    add (mut x) 2\n    100 / (x - 3)\n",
          "requires, overflow, ensures, overflow, divisionByZero!, overflow" },
        // Twice, and what is needed of the value in between
        { "let f () =\n    let mut x = 1\n    add (mut x) 2\n    add (mut x) 3\n    100 / x\n",
          "requires, requires, overflow, ensures, overflow, divisionByZero" },
        { "let f () =\n    let mut x = 60\n    add (mut x) 60\n    add (mut x) 3\n",
          "requires, requires!, overflow, ensures" },
        // Without a promise, nothing is known behind a call.
        { "let clear (n: mut i64): unit = n <- 0\n"
          "let f () =\n    let mut x = 1\n    clear (mut x)\n    100 / x\n",
          "divisionByZero!" },
    }));
    CAPTURE(rest);
    auto const all = verdictsOn(std::string { Add } + std::string { rest });
    CAPTURE(all);
    CHECK(all.ends_with(verdicts));
}

TEST_CASE("verifier.a_requires_that_others_can_break_keeps_its_check")
{
    using endo::typedtree::FileKind;
    using endo::typedtree::MarkState;

    struct TableRow
    {
        FileKind kind {};
        std::string_view start;
        MarkState state {};
    };

    auto const [kind, start, state] = GENERATE(values<TableRow>({
        { .kind = FileKind::Script, .start = "let f", .state = MarkState::Proven },
        { .kind = FileKind::Module, .start = "let f", .state = MarkState::KeepCheck },
        { .kind = FileKind::Module, .start = "let private f", .state = MarkState::Proven },
    }));
    CAPTURE(kind, start);
    auto const source = std::format("{} (n: i64): i64\n    requires n > 0\n  = n\nlet g () = f 1\n", start);
    auto const lowered = endo::frontend::testing::lowered(source, "t.endo", kind);
    REQUIRE(lowered.tree.has_value());
    auto const proofs = prove(*lowered.tree, {}, testing::theSolver());
    REQUIRE(proofs.has_value());
    auto const table = tableOf(*lowered.tree, *proofs);
    REQUIRE(table.size() == 1);
    CHECK(table.begin()->second == state);
}
