// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <format>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/check/TestInference.hpp>
#include <frontend/check/TestLowering.hpp>

/// What runs later, and comprehensions, in the typed tree.
using namespace endo::frontend;
using namespace endo::frontend::testing;

namespace
{

/// Checks that the shape of the tree of each source has its parts.
void checkSamples(std::vector<Sample> const& samples)
{
    auto const missing = missingParts(samples);
    CAPTURE(missing);
    CHECK(missing.empty());
}

} // namespace

TEST_CASE("Lowering: 'lazy'")
{
    checkSamples({
        { .source = "let x = lazy 1", .parts = { "(initTopLevel 0 (lazy (captures) (int 1)))" } },
        { .source = "let f (n: i64) = force (lazy (n * n))",
          .parts = { R"((callDirect (builtin "force") tail (typeArgs 0) (lazy (captures 0) (arith mul )" } },
        // What a function inside it uses comes through it. A call in it is no tail call.
        { .source = "let f (n: i64) = lazy (map (fun x -> x + n) [1])",
          .parts = { R"((lazy (captures 0) (callDirect (builtin "map") (typeArgs 0 0)",
                     R"((lambda (params (1 "x" 0)) (captures 0))" } },
        // Its own locals are no captures.
        { .source = "let f (n: i64) = lazy (let a = n in a + 1)",
          .parts = { R"((lazy (captures 0) (block (cleanup) (let 1 "a" (local 0)))" } },
        // One in another.
        { .source = "let f (n: i64) = lazy (lazy n)",
          .parts = { "(lazy (captures 0) (lazy (captures 0) (local 0)))" } },
    });
}

TEST_CASE("Lowering: clauses in a 'lazy' or 'seq' are checked there")
{
    checkSamples({
        { .source = "let f (n: i64) = lazy (let a = n in { assert a > 0; a })",
          .parts = { "(notChecked) (lazy (captures 0) (block (cleanup) (let 1 \"a\" (local 0)) (block "
                     "(cleanup) (if" } },
        { .source = "let f (n: i64) = seq {\n    assert n > 0\n    yield n\n}",
          .parts = { "(notChecked) (seq (captures 0) (block (cleanup) (if" } },
    });
}

TEST_CASE("Lowering: 'seq'")
{
    checkSamples({
        { .source = "let f (n: i64) = seq { yield n }", .parts = { "(seq (captures 0) (yield (local 0)))" } },
        { .source = "let f (n: i64) = seq {\n    yield 0\n    yield! [n]\n    yield! seq { yield n }\n}",
          .parts = { "(seq (captures 0) (block (cleanup) (yield (int 0)) (yieldAll (list (local 0))) "
                     "(yieldAll (seq (captures 0) (yield (local 0))))))" } },
        // Everywhere that one can stand.
        { .source = "let f (n: i64) = seq {\n    if n > 0 then yield 1 else yield 2\n"
                    "    match n with\n    | 1 -> yield 3\n    | _ -> yield! [4]\n"
                    "    for x in [n] do yield x\n    while false do yield 5\n}",
          .parts = { "(yield (int 1)) (yield (int 2)))",
                     "(arm (literal 1) (yield (int 3))) (arm (wildcard) (yieldAll (list (int 4))))",
                     R"((forList 1 "x" (list (local 0)) (yield (local 1))))",
                     "(while (bool false) (yield (int 5)))" } },
        // A mutable value of its own, and a loop over a sequence.
        { .source = "let f (xs: seq<i64>) = seq {\n    let mut sum = 0\n    for x in xs do\n"
                    "        sum <- sum + x\n        yield sum\n}",
          .parts = { R"((seq (captures 0) (block (cleanup) (let 1 "sum" mutable (int 0)))",
                     R"((forSeq 2 "x" (local 0) (block (cleanup) (assign (local 1))" } },
        { .source = "let f (xs: list<(i64, str)>) = seq { for (n, _) in xs do yield n }",
          .parts = { R"((forList 1 "" (local 0) (match (local 1) (arm (tuple (bind 2 "n") (wildcard)) (yield (local 2)))" } },
        // The marks of a conversion of the element.
        { .source = "let s: seq<i64> = seq { yield 1 }", .parts = { "(seq (captures) (yield (int 1)))" } },
    });
}

TEST_CASE("Lowering: comprehensions are loops")
{
    checkSamples({
        { .source = "let f (xs: list<i64>) = [for x in xs -> x + 1]",
          .parts = { R"((block (cleanup) (let 1 "" mutable (list)) (forList 2 "x" (local 0) (assign (local 1) (case "::" (arith add )",
                     R"((local 2) (int 1)) (local 1)))) (callDirect (builtin "reverse") tail (typeArgs 0) (local 1)))" } },
        { .source = "let f (xs: list<i64>) = [for x in xs when x > 1 -> x]",
          .parts = { R"((forList 2 "x" (local 0) (if (compare gt (local 2) (int 1)) (assign (local 1) (case "::" (local 2) (local 1))) (unit))))" } },
        // The inner loop can use the names of the outer one.
        { .source =
              "let f (xs: list<list<i64>>) = [for x in xs when x != [] -> for y in x when y > 0 -> (x, y)]",
          .parts = { R"((forList 2 "x" (local 0) (if (compare ne )",
                     R"((forList 3 "y" (local 2) (if (compare gt (local 3) (int 0)) (assign (local 1) (case "::" (tuple (local 2) (local 3)) (local 1))) (unit))) (unit))))" } },
        // Numbers are counted, and a sequence can be the source.
        { .source = "let f (n: i64) = [for i in 1..n -> i]",
          .parts = { R"((forRange 2 "i" (int 1) (int 1) (local 0) (assign (local 1))" } },
        { .source = "let f (xs: seq<i64>) = [for x in xs -> x]",
          .parts = { R"((forSeq 2 "x" (local 0) (assign)" } },
        { .source = "let f (xs: list<(i64, str)>) = [for (n, s) in xs when n > 0 -> s]",
          .parts = { R"((forList 2 "" (local 0) (match (local 2) (arm (tuple (bind 3 "n") (bind 4 "s")) (if (compare gt)" } },
        // An early exit leaves the function around it, and a mutable value from outside can change.
        { .source = "let f (xs: list<option<i64>>): option<list<i64>> = Some [for x in xs -> x?]",
          .parts = { R"((exitWith function (case "None")))" } },
        { .source = "let f (xs: list<i64>) =\n    let mut n = 0\n    [for x in xs -> { n <- n + x; n }]",
          .parts = { R"((case "::" (block (cleanup) (assign (local 1))" } },
        { .source = "println [for x in [1] -> x]",
          .parts = { R"((main (notChecked) (cleanup) (callDirect)" } },
        // One in another, and in a function inside a function, for each type.
        { .source = "let f (n: i64) = [for x in [n] -> [for y in [x] -> y]]",
          .parts = { R"((forList 2 "x" (list (local 0)) (assign (local 1) (case "::" (block (cleanup) (let 3 "" mutable (list)))" } },
        { .source =
              "let f (n: i64) =\n    let twice xs = [for x in xs -> (x, x)]\n    (twice [n], twice [true])",
          .parts = { R"((lambda (params)", "(captures)" } },
    });
    // A very long one.
    auto source = std::string { "let f (xs: list<i64>) = [" };
    for (auto const number: std::views::iota(0, 100))
        source += std::format("for x{} in xs when true -> ", number);
    CHECK(shapeOf(source + "1]").contains(R"("x99")"));
}
