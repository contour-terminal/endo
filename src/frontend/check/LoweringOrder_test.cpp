// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <frontend/check/TestLowering.hpp>

/// When things are computed, tail calls, copies of recursive functions and functions with `...rest`.
using namespace endo;
using namespace endo::frontend;
using namespace endo::frontend::testing;

namespace
{

/// A source, and parts that the shape of its tree has.
using Sample = std::pair<std::string_view, std::vector<std::string_view>>;

void check(std::string_view definitions, std::vector<Sample> const& samples)
{
    for (auto const& [rest, parts]: samples)
    {
        auto const source = std::string { definitions } + std::string { rest };
        CAPTURE(source);
        auto const shape = shapeOf(source);
        CAPTURE(shape);
        for (auto const part: parts)
        {
            CAPTURE(part);
            CHECK(shape.contains(part));
        }
    }
}

/// `next` does something each time, and `count` changes with it.
constexpr auto Definitions = std::string_view { "let mut count = 0\n"
                                                "let next () =\n    count <- count + 1\n    count\n"
                                                "let add x y = x + y + 0\n"
                                                "let sum3 x y z = x + y + z\n" };

} // namespace

TEST_CASE("Lowering: what is given to a function is computed in the order of the source")
{
    check(
        Definitions,
        {
            // Each function of a chain is made once, before the function that the chain is.
            { "let g = add (next ()) >> add (next ())",
              { R"((block (cleanup) (let 0 "" (callDirect (topLevel 1) (typeArgs) (unit))) (let 1 "" )"
                R"((callDirect (topLevel 1) (typeArgs) (unit))) (lambda (params (2 "" 0)) (captures 0 1))" } },
            { "let g = add (next ()) << add 1",
              { R"((let 0 "" (callDirect (topLevel 1) (typeArgs) (unit))) (lambda (params (1 "" 0)) )"
                "(captures 0)" } },
            { "let g = add count >> add 1", { R"((let 0 "" (topLevel 0 (typeArgs))) (lambda)" } },
            // All that stands in front of what has to move, moves too.
            { "let f (o: option<i64>) (g: i64 -> i64 -> i64 -> option<i64>) =\n"
              "    next () |> sum3 (next ()) (next ())",
              { R"((block (cleanup) (let 2 "" (callDirect (topLevel 1) (typeArgs) (unit))) (callDirect )"
                "(topLevel 3) tail (typeArgs) (callDirect (topLevel 1) (typeArgs) (unit)) (callDirect "
                "(topLevel 1) (typeArgs) (unit)) (local 2)))" } },
            { "let f (o: i64 -> option<(i64 -> i64)>) (g: i64 -> i64 -> i64) =\n"
              "    next () |> (o (next ())).defaultValue (g (next ()))",
              { R"((block (cleanup) (let 2 "" (callDirect (topLevel 1) (typeArgs) (unit))) (let 3 "" )"
                "(callIndirect (local 0) (callDirect (topLevel 1) (typeArgs) (unit)))) (callIndirect tail "
                "(callDirect (builtin" } },
            // What can change is read when its turn comes.
            { "let f (n: i64) =\n    let mut m = n\n    let a = m |> add (next ())\n    m <- a\n    m",
              { R"((let 2 "a" (block (cleanup) (let 3 "" (local 1)) (callDirect (topLevel 2) (typeArgs) )"
                "(callDirect (topLevel 1) (typeArgs) (unit)) (local 3))))" } },
            { "println (count |> add (next ()))",
              { R"((block (cleanup) (let 0 "" (topLevel 0 (typeArgs))) (callDirect (topLevel 2) (typeArgs) )"
                "(callDirect (topLevel 1) (typeArgs) (unit)) (local 0)))" } },
            // What cannot change stays.
            { "let f (n: i64) = n |> add (next ())",
              { "(callDirect (topLevel 2) tail (typeArgs) (callDirect (topLevel 1) (typeArgs) (unit)) "
                "(local 0))" } },
        });
}

TEST_CASE("Lowering: the condition of a type is checked where a value is made")
{
    check(
        "type Port = i64 where self > 0\ntype S = | A of (i64 where self > 0) | B\n",
        {
            { "let f (n: i64) = Port n",
              { R"((params (0 "n" 0)) (captures) (notChecked) (block (cleanup) (let 1 "" (local 0)) (if )"
                "(callDirect (topLevel 0) (typeArgs) (local 1)) (unit) (unreachable (marks (0 where)))) "
                "(local 1)))" } },
            { "let f (xs: list<i64>) = map Port xs",
              { R"((params (0 "xs" 3)) (captures) (notChecked) (callDirect)",
                R"((lambda (params (1 "" 0)) (captures) (notChecked) (block (cleanup) (let 2 "" (local 1)) (if)" } },
            { "let f (xs: list<i64>) = map A xs",
              { R"((params (0 "xs" 3)) (captures) (notChecked) (callDirect)",
                R"((unreachable (marks (0 where)))) (case "A" (local 2)))" } },
            { "let g = Port >> (_ + 1)",
              { "(main (notChecked)", "(unit) (unreachable (marks (1 where)))) (local 2))" } },
            { "let g = Port",
              { "(main (notChecked)",
                R"((block (cleanup) (let 1 "" (local 0)) (if (callDirect (topLevel 0))" } },
        });
}

TEST_CASE("Lowering: more tail calls")
{
    check(
        {},
        {
            { "let f (n: i64) =\n    println n\n    assert n > 0",
              { R"((callDirect (builtin "println") (typeArgs 0) (local 0)) (if (compare)" } },
            { "let f (n: i64) =\n    println 1\n    println n\n    assume n > 0 because \"so\"\n    assert "
              "n > 1",
              { R"((typeArgs 0) (int 1)) (callDirect (builtin "println") (typeArgs 0) (local 0)) (if (compare)" } },
            { "let f (n: i64) =\n    println n\n    let unused x = x",
              { R"((callDirect (builtin "println") tail)" } },
            { "let f (n: i64) =\n    println n\n    let g x = x\n    let h x = g x\n    assert n > 0",
              { R"((callDirect (builtin "println") (typeArgs 0) (local 0)) (if (compare)" } },
            { "let f (n: i64) =\n    if n > 1 then\n        println n\n        assert n > 0",
              { R"((callDirect (builtin "println") (typeArgs 0) (local 0)) (if (compare)" } },
            { "let f = fun (n: i64) ->\n    println n\n    assert n > 0",
              { R"((callDirect (builtin "println") (typeArgs 0) (local 0)) (if (compare)" } },
            // Its value is ignored, so the call is not the last thing.
            { "let g (n: i64) = n\nlet f (n: i64) =\n    let a = g n\n    assert a > 0",
              { R"((let 1 "a")", "(if (compare gt (local 1) (int 0)) (unit)" } },
            { "let g (n: i64) = n\nlet f (n: i64) =\n    g n\n    assert n > 0",
              { R"((block (cleanup) (let 1 "" (callDirect (topLevel 0) (typeArgs) (local 0))) (if (compare)" } },
            // On the right of `&&` and `||`.
            { "let rec all (n: i64): bool = n == 0 || all (n - 1)", { "(callDirect (topLevel 0) tail" } },
            { "let rec all (n: i64): bool = n == 0 && all (n - 1)", { "(callDirect (topLevel 0) tail" } },
            { "let rec all (n: i64): bool = all (n - 1) && n == 0",
              { "(callDirect (topLevel 0) (typeArgs)" } },
            { "let rec all (n: i64): bool = !(n == 0 || all (n - 1))",
              { "(callDirect (topLevel 0) (typeArgs)" } },
        });
}

TEST_CASE("Lowering: the copies of a recursive group do not need each other")
{
    constexpr auto Group =
        std::string_view { "let h (n: i64) =\n"
                           "    let rec f (k: i64) x = if k == 0 then x else f (k - 1) x\n"
                           "    and g (k: i64) x ys = if k == length ys then f k x else g (k - 1) x ys\n" };
    check(Group,
          {
              { "    let a = f 1 \"a\"\n    let b = g 1 \"a\" [\"b\"]\n    (a, b)",
                { R"((letRec (rec 1 "f")",
                  "(captures 1)",
                  "(captures 1 4)",
                  "(captures 8 11)",
                  R"((rec 4 "g")" } },
              { "    let b = g 1 \"a\" [\"b\"]\n    let a = f 1 \"a\"\n    (a, b)",
                { R"((letRec (rec 1 "f")" } },
              { "    let a = f 1 n\n    let b = g 1 n [n]\n    let c = g 1 true [\"x\"]\n    (a, b, c)",
                { R"((letRec (rec 1 "f")" } },
              { "    let k = fun (y: i64) -> (f y \"a\", g y [n] [\"b\"])\n    k n",
                { R"((letRec (rec 1 "f")" } },
          });
}

TEST_CASE("Lowering: which calls make a list of the last arguments")
{
    check({},
          {
              { "let all ...xs = length xs\nprintln (all 1 2)", { "(list (int 1) (int 2))" } },
              // Only the name itself, as the inference has it.
              { "let all ...xs = length xs\nprintln (all ())",
                { "(callDirect (topLevel 0) (typeArgs 4) (list))" } },
              { "let all ...(xs: list<unit>) = length xs\nprintln (all ())",
                { "(topLevel 0) (typeArgs) (list))" } },
              { "let all ...(xs: list<unit>) = length xs\nprintln (all (()))",
                { "(topLevel 0) (typeArgs) (list (unit)))" } },
              { "let all ...(xs: list<unit>) = length xs\nprintln ((all) [()])",
                { "(topLevel 0) (typeArgs) (list (unit)))" } },
              { "let all ...xs = length xs\nprintln ((all) [1; 2])", { "(list (int 1) (int 2))" } },
              { "let all = fun ...xs -> length xs\nprintln (all [1; 2])", { "(list (int 1) (int 2))" } },
              { "let all (a: i64) ...xs = a + length xs\nprintln ([1; 2] |> (all) 1)",
                { "(int 1) (list (int 1) (int 2))" } },
              { "let f (n: i64) =\n    let all = fun ...xs -> n + length xs\n    all [1; 2]",
                { "(list (int 1) (int 2))" } },
              { "let f (n: i64) =\n    let all ...xs = n + length xs\n    (all) [1; 2]",
                { "(list (int 1) (int 2))" } },
              // A function behind a `.` is not the name either.
              { "let plus (a: i64) ...xs = a + length xs\nlet f (n: i64) = n.plus [1; 2]",
                { "(local 0) (list (int 1) (int 2))" } },
          });
}
