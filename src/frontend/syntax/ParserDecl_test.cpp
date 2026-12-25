// SPDX-License-Identifier: Apache-2.0
// Patterns, types, clauses and declarations.
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <string_view>
#include <variant>

#include <frontend/syntax/TestParser.hpp>

using namespace endo::frontend::syntax;
using endo::frontend::SourceRange;
using testing::outcome;
using testing::parsed;
using testing::Sample;

namespace
{

/// Checks that a source has no errors and prints as expected.
void checkSample(Sample const& sample)
{
    CAPTURE(sample.source);
    CHECK(outcome(sample.source) == sample.printed);
}

/// The text of one line of a source at a place.
[[nodiscard]] std::string_view textAt(std::string_view line, SourceRange const& range)
{
    return line.substr(range.column - 1, range.endColumn - range.column);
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
        { "match x with | 1 | 2 as n -> n", "(match x (arm (| 1 (as 2 n)) n))" },
        { "match x with | a, b as c -> 1", "(match x (arm (tuple a (as b c)) 1))" },
        { "match x with | a :: _ as c, d -> 1", "(match x (arm (tuple (as (:: a _) c) d) 1))" },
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
        { "let f (x: lazy<i64>): seq<seq<str>> = 1", "(let f ((: x (lazy i64))) : (seq (seq str)) 1)" },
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
        { "let x: i64 where p where = 1", "(let x : (where i64 (call p where)) 1)" },
        // The name of a module in front of a value.
        { "let x: Vec<'a, (Limits.max + 1)> = 1", "(let x : (Vec 'a (+ (. Limits max) 1)) 1)" },
        { "let x: Vec<'a, (A.B.max * 2)> = 1", "(let x : (Vec 'a (* (. (. A B) max) 2)) 1)" },
        { "let x: Vec<'a, ((Limits.max + 1) * 2)> = 1", "(let x : (Vec 'a (* (+ (. Limits max) 1) 2)) 1)" },
        { "let x: Vec<(A.B.T, b), (A.B.T)> = 1", "(let x : (Vec (tuple A.B.T b) A.B.T) 1)" },
        { "let x: Vec<(A.T<b>), (A.T -> b)> = 1", "(let x : (Vec (A.T b) (-> A.T b)) 1)" },
        // In brackets, effects may stand on a line of their own.
        { "let f (g: a -> b\n         uses net) = 1", "(let f ((: g (-> a b (uses net)))) 1)" },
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
        { "gc type N = { x: i64 }", "(type gc N (record (: x i64)))" },
        { "/// One.\ngc type N<'a> = | A of 'a\nf", "(type gc N 'a (union (A 'a)))\nf" },
        { "module M =\n    gc type N = { x: i64 }", "(module M (block (type gc N (record (: x i64)))))" },
        { "let gc = 1\ngc", "(let gc 1)\ngc" },
        { "gc 5", "(call gc 5)" },
        // Owners and lending
        { "let f (t: own T) = t", "(let f (own (: t T)) t)" },
        { "let f (b: mut Buffer<i64>) = b", "(let f (mut (: b (Buffer i64))) b)" },
        { "let f (x: own 'a) = x", "(let f (own (: x 'a)) x)" },
        { "let f (g: own T -> unit) = g", "(let f ((: g (-> own T unit))) g)" },
        { "let f (g: own (T -> unit)) = g", "(let f (own (: g (-> T unit))) g)" },
        { "let f (g: (n: mut i64) -> own T -> str) = g", "(let f ((: g (-> mut (: n i64) own T str))) g)" },
        { "f (mut x)", "(call f (mut x))" },
        { "f (mut a.b[1].c) y", "(call f (mut (. (index (. a b) 1) c)) y)" },
        { "own type C closed by C.close = { mut n: i64; name: str }",
          "(type own C closed-by (. C close) (record mut (: n i64) (: name str)))" },
        { "own type C<\'a> closed by close =\n    | A\n    | B of i64",
          "(type own C 'a closed-by close (union (A) (B i64)))" },
        // The words are names elsewhere.
        { "own 5", "(call own 5)" },
        { "let own = 1", "(let own 1)" },
        { "let f (own: i64) = own", "(let f ((: own i64)) own)" },
        { "let f (x: own) = x", "(let f ((: x own)) x)" },
        { "let closed by = by", "(let closed (by) by)" },
        { "type Point = { x: i64; y: i64 }", "(type Point (record (: x i64) (: y i64)))" },
        { "type P =\n    { x: i64 where self > 0\n      type: 'str -> list<str> }",
          "(type P (record (: x (where i64 (> self 0))) (: type (-> 'str (list str)))))" },
        { "type P =\n    {\n        x: i64;\n        y: i64\n    }\n    where self.x < self.y\nf",
          "(type P (record (: x i64) (: y i64)) where (< (. self x) (. self y)))\nf" },
        { "type Shape =\n    | Circle of radius: f64\n    | Rect of f64 * f64\n    | Empty\nf",
          "(type Shape (union (Circle (: radius f64)) (Rect f64 f64) (Empty)))\nf" },
        { "type Color = | Red | Green", "(type Color (union (Red) (Green)))" },
        { "type Color = Red | Green", "(type Color (union (Red) (Green)))" },
        { "type Color =\n    Red\n    | Green\nf", "(type Color (union (Red) (Green)))\nf" },
        { "type Shape = Circle of f64 | Dot", "(type Shape (union (Circle f64) (Dot)))" },
        { "type Box = Box of f64", "(type Box (union (Box f64)))" },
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
        // A modifier in front of a pattern is no name.
        { "let private (a, b) = 1", "(let private (tuple a b) 1)" },
        { "let private [a] = 1", "(let private (list a) 1)" },
        { "let private { a = b } = 1", "(let private (record (a b)) 1)" },
        { "let private _ = 1", "(let private _ 1)" },
        { "let use (a, b) = 1", "(let use (tuple a b) 1)" },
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
        { "uses net\nrequires proof\nf x", "(uses net)\n(requires proof)\n(call f x)" },
        { "requires proof # all of it\n\nf x", "(requires proof)\n(call f x)" },
        { "requires proof", "(requires proof)" },
        { "uses net\nwithout proof\nf x", "(uses net)\n(without proof)\n(call f x)" },
        { "without proof", "(without proof)" },
        { "let without = 1\nwithout proof", "(let without 1)\n(call without proof)" },
        { "let proof = 1", "(let proof 1)" },
        { "uses none\n'a' |> f", "(uses none)\n(|> \"a\" f)" },
        { "while a do\n    invariant x > 0\n    invariant 'n > 0\n    decreases y\n    'a' |> f\n    g",
          "(while a (invariant (> x 0)) (invariant (> 'n 0)) (decreases y) (block (|> \"a\" f) g))" },
        { "for x in xs do\n    invariant x\n      > 0\n    f x\ng",
          "(for x xs (invariant (> x 0)) (call f x))\ng" },
        // The words are reserved only in their positions.
        { "let requires = 1", "(let requires 1)" },
        { "let result = 2", "(let result 2)" },
        { "let f uses = uses + ensures", "(let f (uses) (+ uses ensures))" },
        { "let f (requires: i64) decreases: str = 1", "(let f ((: requires i64) decreases) : str 1)" },
        { "let f x = g requires ensures", "(let f (x) (call g requires ensures))" },
        { "let f x\n    requires decreases > uses\n  = x", "(let f (x) (requires (> decreases uses)) x)" },
        { "fun uses net -> net", "(lambda uses net net)" },
        { "while a do\n    invariant <- 3\n    b", "(while a (block (<- invariant 3) b))" },
        { "uses <- 1", "(<- uses 1)" },
    })));
}

TEST_CASE("A clause can start with a minus", "[frontend][parser]")
{
    checkSample(GENERATE(values<Sample>({
        { "let f x\n    requires -1 < x\n    ensures -x < 1\n    decreases -x\n  = 1",
          "(let f (x) (requires (< -1 x)) (ensures (< (- x) 1)) (decreases (- x)) 1)" },
        { "let f x requires -x > 0 = 1", "(let f (x) (requires (> (- x) 0)) 1)" },
        { "while a do\n    invariant -x > 0\n    invariant -1 < x\n    decreases -x\n    b",
          "(while a (invariant (> (- x) 0)) (invariant (< -1 x)) (decreases (- x)) b)" },
        { "while a do\n    decreases -x\n    b", "(while a (decreases (- x)) b)" },
        { "for x in xs do\n    decreases -(x)\n    b", "(for x xs (decreases (- x)) b)" },
        { "while a do\n    decreases - x\n    b", "(while a (block (- decreases x) b))" },
        { "while a do\n    decreases-1\n    b", "(while a (block (- decreases 1) b))" },
    })));
}

TEST_CASE("A clause that begins a line is one at every indentation", "[frontend][parser]")
{
    checkSample(GENERATE(values<Sample>({
        { "while a do\n    invariant p x\n      decreases y\n    b",
          "(while a (invariant (call p x)) (decreases y) b)" },
        { "while a do\n    invariant p x\n            invariant q\n        decreases y\n    b",
          "(while a (invariant (call p x)) (invariant q) (decreases y) b)" },
        { "while a do\n    invariant\n        p x\n    b", "(while a (invariant (call p x)) b)" },
        { "let f x\n    requires p x\n        requires q\n      ensures r\n  = 1",
          "(let f (x) (requires (call p x)) (requires q) (ensures r) 1)" },
        { "let f x\n    requires\n        p x\n    ensures r\n  = 1",
          "(let f (x) (requires (call p x)) (ensures r) 1)" },
    })));
}

TEST_CASE("The words of clauses are names where no operand follows", "[frontend][parser]")
{
    auto const* const word = GENERATE("uses", "requires", "ensures", "decreases", "invariant");
    // `@` stands for the word.
    auto const& [pattern, printedPattern] = GENERATE(values<Sample>({
        { "let @ = 1", "(let @ 1)" },
        { "print @", "(call print @)" },
        { "print @ x", "(call print @ x)" },
        { "let f x = g @ x", "(let f (x) (call g @ x))" },
        { "@", "@" },
        { "@\n'a b' |> f", "@\n(|> \"a b\" f)" },
        { "@ + 1", "(+ @ 1)" },
        { "@ - x", "(- @ x)" },
        { "@.a", "(. @ a)" },
        { "@[0]", "(index @ 0)" },
        { "@ <- 1", "(<- @ 1)" },
        { "@ |> f", "(|> @ f)" },
        { "f\n    @", "(call f @)" },
        { "f\n    @\n    x", "(call f @ x)" },
        { "f\n    @ + 1", "(+ (call f @) 1)" },
        { "[a;\n @]", "(list a @)" },
        { "f (a,\n   @)", "(call f (tuple a @))" },
        { "{ @ = 2 }", "(record (@ 2))" },
        { "{ a = 1\n  @ = 2 }", "(record (a 1) (@ 2))" },
        { "type T = { a: i64\n           @: i64 }", "(type T (record (: a i64) (: @ i64)))" },
        { "if a then\n    @\nelse\n    @", "(if a @ @)" },
        { "while a do\n    @\n    'a b' |> f", "(while a (block @ (|> \"a b\" f)))" },
        { "while a do\n    @ + 1", "(while a (+ @ 1))" },
        { "module M =\n    let @ = 1\n    let b =\n        @", "(module M (block (let @ 1) (let b @)))" },
    }));
    auto const filled = [&](std::string_view text) {
        auto result = std::string {};
        for (auto const character: text)
            result += character == '@' ? std::string { word } : std::string { character };
        return result;
    };
    auto const source = filled(pattern);
    CAPTURE(source);
    CHECK(outcome(source) == filled(printedPattern));
}

TEST_CASE("Modules, imports and properties", "[frontend][parser]")
{
    checkSample(GENERATE(values<Sample>({
        { "module Math =\n    let private a = 1\n    type T = | A\n\n    let f x =\n        x\nf",
          "(module Math (block (let private a 1) (type T (union (A))) (let f (x) x)))\nf" },
        { "module A =\n    module B =\n        let x = 1\n    open B",
          "(module A (block (module B (block (let x 1))) (open B)))" },
        { "module A = let x = 1", "(module A (block (let x 1)))" },
        { "import Math\nimport Tools.Text", "(import Math)\n(import Tools.Text)" },
        { "open Math\nopen Math with (square, cube)", "(open Math)\n(open Math square cube)" },
        // In front of a name that is not capitalized, or in another place, they are ordinary names.
        { "module load", "(call module load)" },
        { "open file", "(call open file)" },
        { "f open Math", "(call f open Math)" },
        { "let X with get () = a", "(property X (accessor get (()) a))" },
        { "let private X with get (): i64 uses env = a",
          "(property private X (accessor get (()) : i64 (uses env) a))" },
        { "let X with get () = a and set (v) = a <- v",
          "(property X (accessor get (()) a) (accessor set (v) (<- a v)))" },
        { "let X with\n    get () =\n        let v = a\n        v\n    and set (v: i64) =\n        a <- v\n  "
          "      b\nX",
          "(property X (accessor get (()) (block (let v a) v)) (accessor set ((: v i64)) (block (<- a v) "
          "b)))\nX" },
        { "let X\n    with get () = a\n    and set v = a <- v",
          "(property X (accessor get (()) a) (accessor set (v) (<- a v)))" },
        { "let X with get () =\n    a\nand set (v) = b",
          "(property X (accessor get (()) a) (accessor set (v) b))" },
        { "let get = 1\nlet set x = get", "(let get 1)\n(let set (x) get)" },
    })));
}

TEST_CASE("Statements for proofs", "[frontend][parser]")
{
    checkSample(GENERATE(values<Sample>({
        { "assert x > 0 && f x", "(assert (&& (> x 0) (call f x)))" },
        { "assert(x)", "(assert x)" },
        { "assert !x", "(assert (! x))" },
        { "assume x > 0 because \"a\"", "(assume (> x 0) \"a\")" },
        { "assume f x because 'a'", "(assume (call f x) \"a\")" },
        { "assume if a then f b else g c\n    because \"a\"\nd",
          "(assume (if a (call f b) (call g c)) \"a\")\nd" },
        { "match x with | A -> assert b | B -> assume c because \"d\"",
          "(match x (arm A (block (assert b))) (arm B (block (assume c \"d\"))))" },
        { "match x with | None -> unreachable", "(match x (arm None (unreachable)))" },
        { "let assert = 1\nassert\nassert <- 2\nassert[0]",
          "(let assert 1)\nassert\n(<- assert 2)\n(index assert 0)" },
        { "let because = f because assume", "(let because (call f because assume))" },
        { "let unreachable = x.unreachable", "(let unreachable (. x unreachable))" },
    })));
}

TEST_CASE("The programs of the specification have no mistakes", "[frontend][parser]")
{
    checkSample(GENERATE(values<Sample>({
        { R"(let clampIndex (i: i64) (n: i64): i64
    requires n > 0
    ensures result >= 0 && result < n
  = if i < 0 then 0 elif i >= n then n - 1 else i)",
          "(let clampIndex ((: i i64) (: n i64)) : i64 (requires (> n 0)) "
          "(ensures (&& (>= result 0) (< result n))) (if (< i 0) 0 (if (>= i n) (- n 1) i)))" },
        { R"(let average (xs: list<i64>): option<i64>
    requires xs != []
  = match checkedSum xs with
    | Some total -> Some (total / length xs)
    | None -> None)",
          "(let average ((: xs (list i64))) : (option i64) (requires (!= xs (list))) "
          "(match (call checkedSum xs) (arm (Some total) (call Some (/ total (call length xs)))) "
          "(arm None None)))" },
        { R"(type Port = i64 where self >= 1 && self <= 65535

type Vec<'a, 'n: bigint> = list<'a> where length self == 'n

let at (xs: list<'a>) (i: i64 where i >= 0 && i < length xs): 'a = xs[i]
let zipSame (xs: Vec<'a, 'n>) (ys: Vec<'b, 'n>): Vec<('a, 'b), 'n> = unreachable)",
          "(type Port i64 where (&& (>= self 1) (<= self 65535)))\n"
          "(type Vec 'a (: 'n bigint) (list 'a) where (== (call length self) 'n))\n"
          "(let at ((: xs (list 'a)) (: i (where i64 (&& (>= i 0) (< i (call length xs)))))) : 'a (index xs "
          "i))\n"
          "(let zipSame ((: xs (Vec 'a 'n)) (: ys (Vec 'b 'n))) : (Vec (tuple 'a 'b) 'n) (unreachable))" },
        { R"(let rec lengthAppend (xs: list<'a>) (ys: list<'a>): unit
    ensures length (xs @ ys) == length xs + length ys
  = match xs with
    | [] -> ()
    | _ :: rest -> lengthAppend rest ys)",
          "(let rec lengthAppend ((: xs (list 'a)) (: ys (list 'a))) : unit "
          "(ensures (== (call length (@ xs ys)) (+ (call length xs) (call length ys)))) "
          "(match xs (arm (list) ()) (arm (:: _ rest) (call lengthAppend rest ys))))" },
        { R"(let loadConfig (path: str): result<Config, Error>
    uses fs.read
  = unreachable)",
          "(let loadConfig ((: path str)) : (result Config Error) (uses fs.read) (unreachable))" },
        { R"(let gcd (a: i64) (b: i64): i64
    requires a > 0 && b >= 0
    ensures result > 0
  =
    let mut x = a
    let mut y = b
    while y > 0 do
        invariant x > 0 && y >= 0
        decreases y
        let next = x % y
        x <- y
        y <- next
    x)",
          "(let gcd ((: a i64) (: b i64)) : i64 (requires (&& (> a 0) (>= b 0))) (ensures (> result 0)) "
          "(block (let mut x a) (let mut y b) (while (> y 0) (invariant (&& (> x 0) (>= y 0))) (decreases y) "
          "(block (let next (% x y)) (<- x y) (<- y next))) x))" },
    })));
}

TEST_CASE("Clauses, types and declarations have ranges of their own", "[frontend][parser]")
{
    constexpr auto Source = std::string_view { "let f (x: list<(i64 where self > 0)>): a -> (b, c) uses "
                                               "fs.read, net requires x > 0 && y ensures g x = 1" };
    auto const result = parsed(Source);
    REQUIRE(result.diagnostics.empty());
    auto const& binding = std::get<Let>(result.file.statements.front()->node).bindings.front();
    CHECK(textAt(Source, binding.parameters.front().type->range) == "list<(i64 where self > 0)>");
    auto const& list = std::get<NamedType>(binding.parameters.front().type->node);
    CHECK(textAt(Source, list.arguments.front()->range) == "i64 where self > 0");
    auto const& function = std::get<FunctionType>(binding.type->node);
    CHECK(textAt(Source, binding.type->range) == "a -> (b, c) uses fs.read, net");
    CHECK(textAt(Source, function.result->range) == "(b, c)");
    REQUIRE(function.uses.has_value());
    CHECK(textAt(Source, function.uses->range) == "uses fs.read, net");
    CHECK(textAt(Source, function.uses->effects.front().range) == "fs.read");
    REQUIRE(binding.clauses.conditions.size() == 2);
    CHECK(textAt(Source, binding.clauses.conditions.front().range) == "requires x > 0 && y");
    CHECK(textAt(Source, binding.clauses.conditions.front().condition->range) == "x > 0 && y");
    CHECK(textAt(Source, binding.clauses.conditions.back().range) == "ensures g x");
    CHECK(textAt(Source, binding.range) == Source.substr(4));
}

TEST_CASE("The parts of a type declaration have ranges of their own", "[frontend][parser]")
{
    constexpr auto Source =
        std::string_view { "type T<'a, 'n: bigint> = | A of x: 'a * y: Vec<'a, ('n + 1)> | B where p self" };
    auto const result = parsed(Source);
    REQUIRE(result.diagnostics.empty());
    auto const& statement = *result.file.statements.front();
    CHECK(textAt(Source, statement.range) == Source);
    auto const& declaration = std::get<TypeDecl>(statement.node);
    CHECK(textAt(Source, declaration.name.range) == "T");
    CHECK(textAt(Source, declaration.parameters.back().range) == "'n: bigint");
    auto const& first = std::get<UnionDecl>(declaration.definition).cases.front();
    CHECK(textAt(Source, first.range) == "| A of x: 'a * y: Vec<'a, ('n + 1)>");
    CHECK(textAt(Source, first.parts.back().range) == "y: Vec<'a, ('n + 1)>");
    auto const& vector = std::get<NamedType>(first.parts.back().type->node);
    CHECK(textAt(Source, vector.arguments.back()->range) == "('n + 1)");
    CHECK(textAt(Source, declaration.condition->range) == "p self");
}

TEST_CASE("The mark of a type belongs to its declaration", "[frontend][parser]")
{
    constexpr auto Source = std::string_view { "gc type N = { x: i64 }" };
    auto const result = parsed(Source);
    REQUIRE(result.diagnostics.empty());
    auto const& statement = *result.file.statements.front();
    CHECK(textAt(Source, statement.range) == Source);
    auto const& declaration = std::get<TypeDecl>(statement.node);
    REQUIRE(declaration.collected.has_value());
    CHECK(textAt(Source, *declaration.collected) == "gc");
}

TEST_CASE("A marked type is the next definition behind a missing bracket", "[frontend][parser]")
{
    auto const result = parsed("let f = (1 +\ngc type N = { x: i64 }\nlet a = 1");
    CHECK(result.diagnostics.size() == 1);
    CHECK(std::ranges::any_of(result.file.statements, [](StmtPtr const& each) {
        auto const* const type = std::get_if<TypeDecl>(&each->node);
        return type != nullptr && type->collected.has_value();
    }));
    // On a line of its own, it is a name.
    auto const alone = parsed("gc\ntype N = { x: i64 }");
    REQUIRE(alone.file.statements.size() == 2);
    CHECK_FALSE(std::get<TypeDecl>(alone.file.statements.back()->node).collected.has_value());
}
