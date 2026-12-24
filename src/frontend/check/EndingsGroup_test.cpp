// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <format>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>

#include <frontend/check/Endings.hpp>
#include <frontend/check/ProcessorTime_testing.hpp>
#include <frontend/check/TestEndings.hpp>
#include <frontend/check/TestInference.hpp>

using namespace endo::frontend;
using namespace endo::frontend::testing;

TEST_CASE("EndingsGroup: functions that pass on parts to each other end")
{
    checkWithTree(std::to_array<Sample>({
        { .source = "let rec size (t: Tree): i64 = 1 + sizeAll t.items\n"
                    "and sizeAll (ts: list<Tree>): i64 =\n    match ts with\n    | [] -> 0\n"
                    "    | t :: rest -> size t + sizeAll rest",
          .expected = "size Shown, sizeAll Shown" },
        // A third one passes its list on as it is.
        { .source = "let rec size (t: Tree): i64 = 1 + pass t.items\n"
                    "and pass (ts: list<Tree>): i64 = sizeAll ts\n"
                    "and sizeAll (ts: list<Tree>): i64 =\n    match ts with\n    | [] -> 0\n"
                    "    | t :: rest -> size t + sizeAll rest",
          .expected = "size Shown, pass Shown, sizeAll Shown" },
        // The first parameter always stays, and the places differ.
        { .source = "let rec size (k: i64) (t: Tree): i64 = k + sizeAll t.items k\n"
                    "and sizeAll (ts: list<Tree>) (k: i64): i64 =\n    match ts with\n    | [] -> 0\n"
                    "    | t :: rest -> size k t + sizeAll rest k",
          .expected = "size Shown, sizeAll Shown" },
        // One argument arrives twice, and only the second one gets smaller on the way back.
        { .source = "let rec f (xs: list<i64>): i64 = g xs xs\n"
                    "and g (all: list<i64>) (xs: list<i64>): i64 =\n    match xs with\n    | [] -> 0\n"
                    "    | _ :: rest -> f rest + g all rest",
          .expected = "f Shown, g Shown" },
        // Through a lambda, through a function that is nested, and as an argument of a generic function.
        { .source = "let rec size (t: Tree): i64 = t.items |> map (fun c -> other c) |> sum\n"
                    "and other (t: Tree): i64 = size t",
          .expected = "size Shown, other Shown" },
        { .source =
              "let rec size (t: Tree): i64 =\n    let below () = t.items |> map other |> sum\n    below ()\n"
              "and other (t: Tree): i64 = size t",
          .expected = "size Shown, other Shown" },
        { .source =
              "let give (g: 'a -> 'b) (x: 'a): 'b = g x\n"
              "let rec f (xs: list<i64>): i64 =\n    match xs with\n    | [] -> 0\n    | _ :: rest -> give g "
              "rest\n"
              "and g (xs: list<i64>): i64 = f xs",
          .expected = "f Shown, g Shown" },
    }));
}

TEST_CASE("EndingsGroup: numbers that count, and written measures, wait for a proof")
{
    check(std::to_array<Sample>({
        { .source = "let rec isEven (n: i64): bool = if n == 0 then true else isOdd (n - 1)\n"
                    "and isOdd (n: i64): bool = if n == 0 then false else isEven (n - 1)",
          .expected = "isEven WaitsForProof, isOdd WaitsForProof" },
        { .source = "let rec isEven (n: i64): bool = n == 0 || isOdd (n - 1)\n"
                    "and isOdd (n: i64): bool = n != 0 && isEven (n - 1)",
          .expected = "isEven WaitsForProof, isOdd WaitsForProof" },
        // One of them passes the number on.
        { .source = "let rec f (n: i64): i64 = if n > 0 then g (n - 1) else 0\nand g (n: i64): i64 = f n",
          .expected = "f WaitsForProof, g WaitsForProof" },
        // A list that gets shorter needs no proof, whatever the number in front of it does.
        { .source = "let rec f (n: i64) (xs: list<i64>): i64 =\n    match xs with\n    | _ :: r when n > 0 "
                    "-> g (n - "
                    "1) r\n"
                    "    | _ -> 0\nand g (n: i64) (xs: list<i64>): i64 = f n xs",
          .expected = "f Shown, g Shown" },
        { .source = "let rec f (n: i64): i64\n    decreases n\n  = if n > 0 then g (n / 2) else 0\n"
                    "and g (n: i64): i64\n    decreases n\n  = f n",
          .expected = "f WaitsForProof, g WaitsForProof" },
        // What is written has to be proven, also where the parts are enough.
        { .source =
              "let rec f (xs: list<i64>): i64\n    decreases xs\n  =\n    match xs with\n    | [] -> 0\n"
              "    | _ :: r -> g r\nand g (xs: list<i64>): i64 = f xs",
          .expected = "f WaitsForProof, g WaitsForProof" },
    }));
}

TEST_CASE("EndingsGroup: any other circle is not known to end")
{
    check(std::to_array<Sample>({
        { .source = "let rec f (n: i64): i64 = g n\nand g (n: i64): i64 = f n",
          .expected = "f NotShown, g NotShown" },
        { .source = "let rec f (): i64 = g ()\nand g (): i64 = f ()", .expected = "f NotShown, g NotShown" },
        // Up in one call, and down in the next.
        { .source = "let rec f (n: i64): i64 = if n > 0 then g (n - 1) else 0\n"
                    "and g (n: i64): i64 = if n < 9 then f (n + 1) else 0",
          .expected = "f NotShown, g NotShown" },
        // Away from the limit, and without one.
        { .source = "let rec f (n: i64): i64 = if n > 0 then g (n + 1) else 0\nand g (n: i64): i64 = f n",
          .expected = "f NotShown, g NotShown" },
        { .source = "let rec f (n: i64): i64 = g (n - 1)\nand g (n: i64): i64 = f n",
          .expected = "f NotShown, g NotShown" },
        // A list that gets shorter in one call and longer in the next.
        { .source =
              "let rec f (xs: list<i64>): i64 =\n    match xs with\n    | [] -> 0\n    | _ :: r -> g r\n"
              "and g (xs: list<i64>): i64 = f (1 :: xs)",
          .expected = "f NotShown, g NotShown" },
        // One call of three does not make it smaller, and goes round without the others.
        { .source =
              "let rec f (xs: list<i64>): i64 =\n    match xs with\n    | [] -> 0\n    | _ :: r -> g r\n"
              "and g (xs: list<i64>): i64 = h xs\n"
              "and h (xs: list<i64>): i64 = f xs + g xs",
          .expected = "f NotShown, g NotShown, h NotShown" },
        // The same with a function that calls itself.
        { .source =
              "let rec f (xs: list<i64>): i64 =\n    match xs with\n    | [] -> 0\n    | _ :: r -> g r\n"
              "and g (xs: list<i64>): i64 = f xs + g xs",
          .expected = "f NotShown, g NotShown" },
        // Two circles share `f`, and only one of them ends.
        { .source = "let rec f (xs: list<i64>): i64 =\n    match xs with\n    | [] -> 0\n    | _ :: r -> g r "
                    "+ h xs\n"
                    "and g (xs: list<i64>): i64 = f xs\nand h (xs: list<i64>): i64 = f xs",
          .expected = "f NotShown, g NotShown, h NotShown" },
        // Each call makes another list smaller, and the other one gets its place.
        { .source = "let rec f (xs: list<i64>) (ys: list<i64>): i64 =\n    match xs with\n    | [] -> 0\n"
                    "    | _ :: r -> g r ys\n"
                    "and g (xs: list<i64>) (ys: list<i64>): i64 =\n    match ys with\n    | [] -> 0\n"
                    "    | _ :: r -> f (1 :: xs) r + f ys ys",
          .expected = "f NotShown, g NotShown" },
        // The number of the function around it is not that of the nested one.
        { .source =
              "let rec f (n: i64): i64 =\n    let again (k: i64): i64 = if k > 0 then g (k - 1) else 0\n"
              "    again n\nand g (n: i64): i64 = f n",
          .expected = "f NotShown, g NotShown" },
        // A function that is not generic can call what it gets with anything.
        { .source =
              "let give (g: i64 -> i64) (n: i64): i64 = g (n + 1)\n"
              "let rec f (n: i64): i64 = if n > 0 then give g (n - 1) else 0\nand g (n: i64): i64 = f n",
          .expected = "f NotShown, g NotShown" },
        { .source = "let rec f (n: i64): i64 = if n > 0 then g f (n - 1) else 0\n"
                    "and g (h: i64 -> i64) (n: i64): i64 = if n > 5 then f n else h (n + 1)",
          .expected = "f NotShown, g NotShown" },
        // A measure at one of three says nothing about the others.
        { .source = "let rec f (n: i64): i64\n    decreases n\n  = if n > 0 then g (n / 2) else 0\n"
                    "and g (n: i64): i64 = h n\nand h (n: i64): i64 = f n",
          .expected = "f NotShown, g NotShown, h NotShown" },
    }));
}

TEST_CASE("EndingsGroup: a function outside of the circle does not matter")
{
    check(std::to_array<Sample>({
        { .source = "let rec f (n: i64): i64 = g n\nand g (n: i64): i64 = n", .expected = "" },
        { .source = "let rec start (n: i64): i64 = f [n]\n"
                    "and f (xs: list<i64>): i64 =\n    match xs with\n    | [] -> 0\n    | _ :: r -> g r\n"
                    "and g (xs: list<i64>): i64 = f xs",
          .expected = "f Shown, g Shown" },
        // Two circles in one group, of which one uses the other.
        { .source = "let rec f (n: i64): i64 = g n\nand g (n: i64): i64 = f n + h [n]\n"
                    "and h (xs: list<i64>): i64 =\n    match xs with\n    | [] -> 0\n    | _ :: r -> k r\n"
                    "and k (xs: list<i64>): i64 = h xs",
          .expected = "f NotShown, g NotShown, h Shown, k Shown" },
    }));
}

TEST_CASE("EndingsGroup: a measure can name a parameter that changes places with another one")
{
    check(std::to_array<Sample>({
        { .source = "let rec f (a: i64) (b: i64): i64\n    decreases a\n  = if a > 0 then g b a else 0\n"
                    "and g (a: i64) (b: i64): i64\n    decreases b\n  = f a b",
          .expected = "f WaitsForProof, g WaitsForProof" },
        // Without the exchange, nothing changes.
        { .source = "let rec f (a: i64) (b: i64): i64\n    decreases a\n  = if a > 0 then g a b else 0\n"
                    "and g (a: i64) (b: i64): i64 = f a b",
          .expected =
              "f NotShown, g NotShown\n2:5 nothing in this 'decreases' changes from one call to the next -> "
              "name what gets smaller, or write: uses diverge\n" },
    }));
}

TEST_CASE("EndingsGroup: large circles")
{
    // Only the last parameter gets smaller, and each function gets it from the one in front.
    auto shown = std::string { "let rec g0 (a: i64) (b: i64) (xs: list<i64>): i64 =\n    match xs with\n"
                               "    | [] -> 0\n    | _ :: r -> g199 a b r\n" };
    // Each function gets one parameter twice, so there are more ways to choose than can be tried.
    auto many = std::string { "let rec g0 (a: i64) (b: i64): i64 = g199 a a\n" };
    for (auto const index: std::views::iota(1, 200))
    {
        shown +=
            std::format("and g{} (a: i64) (b: i64) (xs: list<i64>): i64 = g{} a b xs\n", index, index - 1);
        many +=
            std::format("and g{} (a: i64) (b: i64): i64 = g{} a a + g{} b b\n", index, index - 1, index - 1);
    }
    for (auto const& [source, ending]: { std::pair { shown, Ending::Shown }, { many, Ending::NotShown } })
    {
        auto const result = inferred(source);
        REQUIRE(result.diagnostics.empty());
        auto reports = Reports {};
        auto endings = Endings {};
        auto const seconds =
            timeOf([&] { endings = findEndings(result.file, Catalogue::builtIn(), {}, reports); });
        CHECK(seconds < 1.0);
        CHECK(endings.functions.size() == 200);
        CHECK(std::ranges::all_of(endings.functions | std::views::values,
                                  [&](EndingOf const& each) { return each.ending == ending; }));
    }
}
