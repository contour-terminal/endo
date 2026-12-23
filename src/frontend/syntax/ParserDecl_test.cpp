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

TEST_CASE("Type declarations", "[frontend][parser]")
{
    checkSample(GENERATE(values<Sample>({
        { "type Port = i64 where self >= 1 && self <= 65535",
          "(type Port i64 where (&& (>= self 1) (<= self 65535)))" },
        { "type Vec<'a, 'n: bigint> = list<'a> where length self == 'n",
          "(type Vec 'a (: 'n bigint) (list 'a) where (== (call length self) 'n))" },
        { "type Vec<'a>= list<'a> where p self", "(type Vec 'a (list 'a) where (call p self))" },
        { "type F =\n    i64 -> str\n    where p self", "(type F (-> i64 str) where (call p self))" },
        { "type Point = { x: i64; y: i64 }", "(type Point (record (: x i64) (: y i64)))" },
        { "type P =\n    { x: i64 where self > 0\n      type: 'str -> list<str> }",
          "(type P (record (: x (where i64 (> self 0))) (: type (-> 'str (list str)))))" },
        { "type P =\n    {\n        x: i64;\n        y: i64\n    }\n    where self.x < self.y\nf",
          "(type P (record (: x i64) (: y i64)) where (< (. self x) (. self y)))\nf" },
        { "type Shape =\n    | Circle of radius: f64\n    | Rect of f64 * f64\n    | Empty\nf",
          "(type Shape (union (Circle (: radius f64)) (Rect f64 f64) (Empty)))\nf" },
        { "type Color = | Red | Green", "(type Color (union (Red) (Green)))" },
        { "type T =\n| A\n| B of (i64 where self > 0)", "(type T (union (A) (B (where i64 (> self 0)))))" },
        { "type T =\n    | A of i64\n    | B\n    where p self",
          "(type T (union (A i64) (B)) where (call p self))" },
        { "type Tree<'a> =\n    | Leaf\n    | Node of Tree<'a> * 'a * Tree<'a>",
          "(type Tree 'a (union (Leaf) (Node (Tree 'a) 'a (Tree 'a))))" },
        { "type Knot = | Knot of (Knot -> i64)", "(type Knot (union (Knot (-> Knot i64))))" },
        // Behind the declaration a tick starts a string again.
        { "type T = | A of 'a\n'b' |> f", "(type T (union (A 'a)))\n(|> \"b\" f)" },
        { "type T = i64 where self > 'n\n'b c' |> f", "(type T i64 where (> self 'n))\n(|> \"b c\" f)" },
        { "type T = { x: 'a }; 'b' |> f", "(type T (record (: x 'a)))\n(|> \"b\" f)" },
        { "let f x =\n    type T = { x: i64 }\n    x", "(let f (x) (block (type T (record (: x i64))) x))" },
    })));
}

TEST_CASE("Definitions with clauses", "[frontend][parser]")
{
    checkSample(GENERATE(values<Sample>({
        { "let private f x = x", "(let private f (x) x)" },
        { "let export mut X = 1", "(let export mut X 1)" },
        { "let rec private f x = x", "(let private rec f (x) x)" },
        { "let f (x: i64): i64\n    uses fs.read, net\n    requires x > 0\n    requires x < 9\n"
          "    ensures result > x\n    decreases (x, 1)\n  = x",
          "(let f ((: x i64)) : i64 (uses fs.read net) (requires (> x 0)) (requires (< x 9)) "
          "(ensures (> result x)) (decreases (tuple x 1)) x)" },
        { "let f x\n    requires g x\n      && x > 0\n    && x < 9\n=\n    x",
          "(let f (x) (requires (&& (&& (call g x) (> x 0)) (< x 9))) x)" },
        { "let f x\n    requires if a then b else c\n    ensures d\n  = x",
          "(let f (x) (requires (if a b c)) (ensures d) x)" },
        { "let f x: str uses net = x", "(let f (x) : str (uses net) x)" },
        { "let f x uses net = x", "(let f (x) (uses net) x)" },
        { "let f x: str uses none requires g x ensures h = x",
          "(let f (x) : str (uses none) (requires (call g x)) (ensures h) x)" },
        { "let f x: a -> b uses net = x", "(let f (x) : (-> a b (uses net)) x)" },
        { "let f x: a -> b\n    uses net\n  = x", "(let f (x) : (-> a b) (uses net) x)" },
        { "let f x: i64 where result > 0\n    ensures g 'n\n  = 'n m'",
          "(let f (x) : (where i64 (> result 0)) (ensures (call g 'n)) \"n m\")" },
        { "let f x =\n    let g y\n        requires y\n      = y\n    g x",
          "(let f (x) (block (let g (y) (requires y) y) (call g x)))" },
        { "let rec f x\n    decreases x\n  = g x\nand g x\n    decreases x\n  = f x",
          "(let rec f (x) (decreases x) (call g x) and g (x) (decreases x) (call f x))" },
        { "uses fs.read, net\nf x", "(uses fs.read net)\n(call f x)" },
        { "uses none\n'a' |> f", "(uses none)\n(|> \"a\" f)" },
        { "while a do\n    invariant x > 0\n    invariant 'n > 0\n    decreases y\n    'a' |> f\n    g",
          "(while a (invariant (> x 0)) (invariant (> 'n 0)) (decreases y) (block (|> \"a\" f) g))" },
        { "for x in xs do\n    invariant x\n      > 0\n    f x\ng",
          "(for x xs (invariant (> x 0)) (call f x))\ng" },
        // The words are reserved only in their positions.
        { "let requires = 1", "(let requires 1)" },
        { "let result = 2", "(let result 2)" },
        { "let private = 1\nprivate", "(let private 1)\nprivate" },
        { "let f uses = uses + ensures", "(let f (uses) (+ uses ensures))" },
        { "let f (requires: i64) decreases: str = 1", "(let f ((: requires i64) decreases) : str 1)" },
        { "let f x = g requires ensures", "(let f (x) (call g requires ensures))" },
        { "let f x\n    requires decreases > uses\n  = x", "(let f (x) (requires (> decreases uses)) x)" },
        { "fun uses net -> net", "(lambda uses net net)" },
        { "while a do\n    invariant <- 3\n    b", "(while a (block (<- invariant 3) b))" },
        { "uses <- 1", "(<- uses 1)" },
    })));
}
