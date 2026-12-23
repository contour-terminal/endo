// SPDX-License-Identifier: Apache-2.0
// Patterns, types, clauses and declarations.
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <frontend/syntax/TestParser.hpp>

using namespace endo::frontend::syntax;
using testing::outcome;
using testing::Sample;

namespace
{

/// Checks that a source has no errors and prints as expected.
void checkSample(Sample const& sample)
{
    CAPTURE(sample.source);
    CHECK(outcome(sample.source) == sample.printed);
}

} // namespace

TEST_CASE("Patterns", "[frontend][parser]")
{
    checkSample(GENERATE(values<Sample>({
        { "match x with | [] -> 1 | [_] -> 2", "(match x (arm (list) 1) (arm (list _) 2))" },
        { "match x with | [a; Some b; (c, 0)] -> 1", "(match x (arm (list a (Some b) (tuple c 0)) 1))" },
        { "match x with | [a;] -> 1", "(match x (arm (list a) 1))" },
        { "match x with | a :: b :: [] -> 1", "(match x (arm (:: a (:: b (list))) 1))" },
        { "match x with | Some a :: _ -> 1", "(match x (arm (:: (Some a) _) 1))" },
        { "match x with | (a, b) :: rest when a > b -> 1",
          "(match x (arm (:: (tuple a b) rest) when (> a b) 1))" },
        { "match x with | { a; b = 1; _ } -> 1", "(match x (arm (record (a) (b 1) _) 1))" },
        { "match x with | { a = { b = Some { c; d = None } } } -> 1",
          "(match x (arm (record (a (record (b (Some (record (c) (d None))))))) 1))" },
        { "match x with | { type = 'a' | 'b' } -> 1", "(match x (arm (record (type (| \"a\" \"b\"))) 1))" },
        { "match x with | {\n    a = 1\n    b\n  } -> 1", "(match x (arm (record (a 1) (b)) 1))" },
        { "match x with | Error { code; message } -> 1",
          "(match x (arm (Error (record (code) (message))) 1))" },
        { "match x with | Some [a] -> 1", "(match x (arm (Some (list a)) 1))" },
        { "match x with | 1 | 2 -> 1 | -3 | 4.5 -> 2", "(match x (arm (| 1 2) 1) (arm (| -3 4.5) 2))" },
        { "match x with | 'a' | \"b\" -> 1 | true -> 2", "(match x (arm (| \"a\" \"b\") 1) (arm true 2))" },
        { "match x with | Some (1 | 2) -> 1", "(match x (arm (Some (| 1 2)) 1))" },
        { "match x, y with | None, _ | _, None -> 1",
          "(match (tuple x y) (arm (| (tuple None _) (tuple _ None)) 1))" },
        // A `|` on a new line belongs to the pattern if there was no `->` yet.
        { "match x with\n| 1\n| 2 -> 1\n| _ -> 2", "(match x (arm (| 1 2) 1) (arm _ 2))" },
        { "match x with | 5 as n -> n", "(match x (arm (as 5 n) n))" },
        { "match x with | (a :: _) as all -> 1", "(match x (arm (as (:: a _) all) 1))" },
        { "match x with | 1 | 2 as n -> n", "(match x (arm (as (| 1 2) n) n))" },
        { "match x with | a, b as both -> 1", "(match x (arm (as (tuple a b) both) 1))" },
        { "match x with | Math.Circle r -> 1", "(match x (arm (Math.Circle r) 1))" },
        { "match x with | () -> 1", "(match x (arm () 1))" },
        { "let { x; y } = p", "(let (record (x) (y)) p)" },
        { "let [a; b] = xs", "(let (list a b) xs)" },
        { "let a :: rest = xs", "(let (:: a rest) xs)" },
        { "let f [a] { x } (Some y) = a", "(let f ((list a) (record (x)) (Some y)) a)" },
        { "fun (a, (b, c)) -> a", "(lambda (tuple a (tuple b c)) a)" },
        { "for { name; _ } in xs do f name", "(for (record (name) _) xs (call f name))" },
    })));
}

TEST_CASE("Types", "[frontend][parser]")
{
    checkSample(GENERATE(values<Sample>({
        { "let f (xs: list<i64>) = 1", "(let f ((: xs (list i64))) 1)" },
        { "let x: result<Config, Error> = 1", "(let x : (result Config Error) 1)" },
        { "let x: list<list<i64>> = 1", "(let x : (list (list i64)) 1)" },
        { "let x: list<list<list<i64>>>= 1", "(let x : (list (list (list i64))) 1)" },
        { "let x: list<i64>= 1", "(let x : (list i64) 1)" },
        { "let x: Vec<('a, 'b), 'n> = 1", "(let x : (Vec (tuple 'a 'b) 'n) 1)" },
        { "let x: Vec<'a, 3> = 1", "(let x : (Vec 'a 3) 1)" },
        { "let x: Vec<'a, ('n + 'm)> = 1", "(let x : (Vec 'a (+ 'n 'm)) 1)" },
        { "let x: Vec<'a, (('n + 1) * 2)> = 1", "(let x : (Vec 'a (* (+ 'n 1) 2)) 1)" },
        { "let x: Vec<'a, (length xs)> = 1", "(let x : (Vec 'a (call length xs)) 1)" },
        { "let x: Vec<'a, (r.size - 1)> = 1", "(let x : (Vec 'a (- (. r size) 1)) 1)" },
        { "let x: Vec<'a, (2 * n)> = 1", "(let x : (Vec 'a (* 2 n)) 1)" },
        { "let x: Vec<((a, b), M.T), n> = 1", "(let x : (Vec (tuple (tuple a b) M.T) n) 1)" },
        { "let x: list<(i64 where self > 0)> = 1", "(let x : (list (where i64 (> self 0))) 1)" },
        { "let x: list<(i64 -> str)> = 1", "(let x : (list (-> i64 str)) 1)" },
        { "let x: list<\n  i64\n> = 1", "(let x : (list i64) 1)" },
        { "let x: (i64, str) = 1", "(let x : (tuple i64 str) 1)" },
        { "let x: () = 1", "(let x : () 1)" },
        { "let x: Math.Shape = 1", "(let x : Math.Shape 1)" },
        { "let f (g: a -> b -> c) = 1", "(let f ((: g (-> a b c))) 1)" },
        { "let f (g: a -> (b -> c)) = 1", "(let f ((: g (-> a (-> b c)))) 1)" },
        { "let f (g: (a -> b) -> c) = 1", "(let f ((: g (-> (-> a b) c))) 1)" },
        { "let f (g: (i: i64 where i >= 0) -> str uses net) = 1",
          "(let f ((: g (-> (: i (where i64 (>= i 0))) str (uses net)))) 1)" },
        { "let f (g: a -> (b -> c uses net) uses fs.read, env) = 1",
          "(let f ((: g (-> a (-> b c (uses net)) (uses fs.read env)))) 1)" },
        { "let f (g: a -> b uses none) = 1", "(let f ((: g (-> a b (uses none)))) 1)" },
        { "let f (i: i64 where i >= 0 && i < length xs) = 1",
          "(let f ((: i (where i64 (&& (>= i 0) (< i (call length xs)))))) 1)" },
        { "let x: i64 where self != 0 = 1", "(let x : (where i64 (!= self 0)) 1)" },
        { "let x: str where\n    length self\n      > 1 = 1",
          "(let x : (where str (> (call length self) 1)) 1)" },
        { "fun (x: 'a) -> 'a'", "(lambda (: x 'a) \"a\")" },
        { "fun x: i64 -> 'a'", "(lambda x : i64 \"a\")" },
        { "fun x: (i64 -> i64) -> 'a'", "(lambda x : (-> i64 i64) \"a\")" },
        { "fun x: i64 where result > x -> 'a'", "(lambda x : (where i64 (> result x)) \"a\")" },
        { "let f (x: 'a): 'a = 'a'", "(let f ((: x 'a)) : 'a \"a\")" },
        { "let f (x: 'a where g (fun (y: 'b) -> 'n) x) = 'b'",
          "(let f ((: x (where 'a (call g (lambda (: y 'b) 'n) x)))) \"b\")" },
        { "(f (fun (x: i64 where g _.a) -> x) _)",
          "(lambda _ (call f (lambda (: x (where i64 (call g (lambda _ (. _ a))))) x) _))" },
        { "let where = 1\nwhere", "(let where 1)\nwhere" },
    })));
}
