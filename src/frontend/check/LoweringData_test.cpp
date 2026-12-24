// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <frontend/check/TestInference.hpp>
#include <frontend/check/TestLowering.hpp>

/// Records, unions and patterns in the typed tree.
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

/// Checks that the text of the tree of each source has its parts, with types and places.
void checkTexts(std::vector<Sample> const& samples)
{
    auto const missing = missingParts(samples, [](std::string_view source) { return treeOf(source); });
    CAPTURE(missing);
    CHECK(missing.empty());
}

} // namespace

TEST_CASE("Lowering: declarations of types")
{
    checkTexts({
        { .source = "type P = { x: i64; name: str }",
          .parts = { "(record \"\" \"P\" 0\n    (field \"x\" ", "\n    (field \"name\" " } },
        { .source = "type S =\n    | A\n    | B of i64\n    | C of x: i64 * y: str",
          .parts = { "(union \"\" \"S\" 0\n    (case \"A\")\n    (case \"B\" (field \"\" ",
                     R"((case "C" (field "x" )" } },
        { .source = "type Pair<'a, 'b> = { second: 'b; first: 'a }",
          .parts = { "(0 (var 1))",
                     "(1 (var 0))",
                     "(record \"\" \"Pair\" 2\n    (field \"second\" 0)\n    (field \"first\" 1))" } },
        // A type with a condition is its base type.
        { .source = "type Port = i64 where self > 0\ntype H = { port: Port; all: list<Port> }",
          .parts = { "(0 i64)", "(3 (list 0))", R"((field "port" 0))", R"((field "all" 3))" } },
        { .source = "type Few<'a> = list<'a> where true\ntype H = { ports: Few<Few<str>> }",
          .parts = { "(4 str)", "(5 (list 4))", "(6 (list 5))", R"((field "ports" 6))" } },
        { .source = "module M =\n    type P = { x: i64 }\nlet f (p: M.P) = p.x",
          .parts = { R"((named "" "M.P"))", R"((record "" "M.P" 0)" } },
        // The fields can use built-in records.
        { .source = "type H = { size: Size }",
          .parts = { R"((record "builtin" "Size" 0)", R"((field "size" )" } },
        // Types that use each other.
        { .source = "type A = | A of B\ntype B = | None2 | B of A",
          .parts = { "(union \"\" \"A\" 0\n    (case \"A\" (field \"\" ", R"((union "" "B" 0)" } },
    });
}

TEST_CASE("Lowering: records")
{
    constexpr auto Point = std::string_view { "type P = { x: i64; y: i64 }\n" };
    auto const with = [&](std::string_view rest) {
        return std::string { Point } + std::string { rest };
    };
    auto const literal = with("let p = { y = 1; x = 2 }");
    auto const copy = with("let f (p: P) = { p with y = 3 }");
    auto const field = with("let f (p: P) = p.x + p.y");
    checkSamples({
        { .source = literal, .parts = { R"((initTopLevel 0 (record ("y" "x") (int 1) (int 2))))" } },
        { .source = copy, .parts = { R"((updateRecord ("y") (local 0) (int 3)))" } },
        { .source = field,
          .parts = { R"((arith add (marks (0 overflow)) (field "x" (local 0)) (field "y" (local 0))))" } },
        { .source = "let f (e: Error) = e.message", .parts = { R"((field "message" (local 0)))" } },
        { .source = "let m = { bits = 420 }", .parts = { R"((record ("bits") (int 420)))" } },
        // A field that holds a function.
        { .source = "type T = { run: i64 -> i64 }\nlet f (t: T) = t.run 3",
          .parts = { R"((callIndirect tail (field "run" (local 0)) (int 3)))" } },
    });
}

TEST_CASE("Lowering: cases of unions, options and results")
{
    constexpr auto Shape =
        std::string_view { "type S = | Empty | Circle of f64 | Rect of w: i64 * h: i64\n" };
    auto const with = [&](std::string_view rest) {
        return std::string { Shape } + std::string { rest };
    };
    auto const plain = with("let s = Empty");
    auto const one = with("let s = Circle 1.0");
    auto const several = with("let s = Rect (1, 2)");
    auto const pair = with("let f (p: (i64, i64)) = Rect p");
    auto const asValue = with("let make = map Circle");
    auto const pairValue = with("let make = map Rect");
    auto const piped = with("let s = 1.0 |> Circle");
    checkSamples({
        { .source = plain, .parts = { R"((initTopLevel 0 (case "Empty")))" } },
        { .source = one, .parts = { R"((initTopLevel 0 (case "Circle" (float 1.0))))" } },
        { .source = several, .parts = { R"((initTopLevel 0 (case "Rect" (int 1) (int 2))))" } },
        { .source = pair,
          .parts = { R"((match (local 0) (arm (tuple (bind 1 "") (bind 2 "")) (case "Rect" (local 1) (local )"
                     "2))))" } },
        { .source = asValue,
          .parts = { R"((lambda (params (0 "" 0)) (captures) (notChecked) (case "Circle" (local 0))))" } },
        { .source = pairValue,
          .parts = { R"((match (local 0) (arm (tuple (bind 1 "") (bind 2 "")) (case "Rect")" } },
        { .source = piped, .parts = { R"((initTopLevel 0 (case "Circle" (float 1.0))))" } },
        { .source = "let x = Some 1", .parts = { R"((case "Some" (int 1)))" } },
        { .source = "let x: option<i64> = None", .parts = { R"((case "None"))" } },
        { .source = "let x: result<i64, str> = Ok 1", .parts = { R"((case "Ok" (int 1)))" } },
        { .source = R"(let x: result<i64, str> = Error "no")",
          .parts = { R"((case "Error" (string "no")))" } },
        { .source = "let x = Some (1, 2)", .parts = { R"((case "Some" (tuple (int 1) (int 2))))" } },
        { .source = "let xs = map Some [1]", .parts = { R"((case "Some" (local 0)))" } },
    });
}

TEST_CASE("Lowering: patterns")
{
    checkSamples({
        { .source =
              "let f (x: i64) =\n    match x with\n    | 1 | -2 -> 3\n    | n when n > 5 -> n\n    | _ -> 0",
          .parts = { "(match (local 0) (arm (or (literal 1) (literal -2)) (int 3))",
                     R"((arm (bind 1 "n") (guard (compare gt (local 1) (int 5))) (local 1)))",
                     "(arm (wildcard) (int 0))" } },
        { .source = "let f x =\n    match x with\n    | \"a\" -> true\n    | _ -> false",
          .parts = { R"((literal "a"))" } },
        { .source = "let f x =\n    match x with\n    | true -> 1\n    | false -> 2",
          .parts = { "(literal true)", "(literal false)" } },
        { .source = "let f x =\n    match x with\n    | 1.5 -> 1\n    | _ -> 2",
          .parts = { "(literal 1.5)" } },
        { .source = "let f x =\n    match x with\n    | 0x10 -> 1\n    | _ -> 2",
          .parts = { "(literal 16)" } },
        { .source = "let f (s: Size) =\n    match s with\n    | 1KB -> 1\n    | _ -> 2",
          .parts = { R"((record ("bytes") (literal 1024)))" } },
        { .source = "let f xs =\n    match xs with\n    | [] -> 0\n    | [a; _] -> a\n    | a :: _ as all -> "
                    "all[0] + "
                    "a",
          .parts = { "(arm (list) (int 0))",
                     R"((arm (list (bind 1 "a") (wildcard)) (local 1)))",
                     "(as ",
                     "(cons (bind " } },
        // Both alternatives give the same local.
        { .source = "let f (o: result<i64, i64>) =\n    match o with\n    | Ok n | Error n -> n",
          .parts = { R"((or (case "Ok" (bind 1 "n")) (case "Error" (bind 1 "n"))))", "(local 1)" } },
        { .source =
              "type S = | C of i64 * str | D\nlet f s =\n    match s with\n    | C _ -> 1\n    | D -> 2",
          .parts = { R"((case "C" (wildcard) (wildcard)))" } },
        { .source =
              "type S = | C of i64 * str | D\nlet f s =\n    match s with\n    | C (n, _) -> n\n    | D -> 2",
          .parts = { R"((case "C" (bind 1 "n") (wildcard)))" } },
        { .source =
              "let f (o: option<(i64, str)>) =\n    match o with\n    | Some (n, _) -> n\n    | None -> 2",
          .parts = { R"((case "Some" (tuple (bind 1 "n") (wildcard))))", R"((case "None"))" } },
        { .source = "type P = { x: i64; y: i64 }\nlet f p =\n    match p with\n    | { x = 0; y } -> y\n    "
                    "| { y = 1; "
                    "_ } -> 2\n    | _ -> 3",
          .parts = { R"((record ("x" "y") (literal 0) (bind 1 "y")))", R"((record ("y") (literal 1)))" } },
        // A call at the end of an arm.
        { .source =
              "let rec f (xs: list<i64>): i64 =\n    match xs with\n    | [] -> 0\n    | _ :: rest -> f rest",
          .parts = { "(callDirect (topLevel 0) tail (typeArgs) (local 1))" } },
    });
}

TEST_CASE("Lowering: patterns that always fit")
{
    constexpr auto Types = std::string_view { "type P = { x: i64; y: i64 }\ntype W = | W of i64 * str\n" };
    auto const with = [&](std::string_view rest) {
        return std::string { Types } + std::string { rest };
    };
    auto const parameter = with("let f ({ x; _ }: P) = x");
    auto const inLet = with("let f w =\n    let (W (n, _)) = w\n    n");
    auto const top = with("let { x = a; y = b } = { x = 1; y = 2 }");
    auto const lambda = with("let f = map (fun (W (n, _)) -> n)");
    auto const loop = with("let f (ps: list<P>) =\n    for { x; _ } in ps do\n        println x");
    auto const choice = std::string { "let f (o: result<i64, i64>) =\n    let (Ok n | Error n) = o\n    n" };
    auto const topChoice = std::string { "let (Ok n | Error n): result<i64, i64> = Ok 1\nprintln n" };
    checkSamples({
        { .source = parameter,
          .parts = { R"((match (local 0) (arm (record ("x") (bind 1 "x")) (local 1))))" } },
        { .source = inLet,
          .parts = { R"((let 2 "n" (match (local 1) (arm (case "W" (bind 3 "n") (wildcard)) (local 3)))))" } },
        { .source = top,
          .parts = { R"((arm (record ("x" "y") (bind 0 "a") (bind 1 "b")) (block (cleanup) (initTopLevel 0)" } },
        { .source = lambda, .parts = { R"((arm (case "W" (bind 1 "n") (wildcard)) (local 1)))" } },
        { .source = loop,
          .parts = { R"((forList 1 "" (local 0) (match (local 1) (arm (record ("x") (bind 2 "x")))" } },
        { .source = choice,
          .parts = { R"((let 2 "n")", R"((or (case "Ok" (bind 3 "n")) (case "Error" (bind 3 "n"))))" } },
        { .source = topChoice, .parts = { R"((or (case "Ok" (bind 0 "n")) (case "Error" (bind 0 "n"))))" } },
    });
}

TEST_CASE("Lowering: which case an option or result is")
{
    checkSamples({
        { .source = "let f (o: option<i64>) = o.isSome",
          .parts = { R"((match (local 0) (arm (case "Some" (wildcard)) (bool true)) (arm (case "None") (bool )"
                     "false)))" } },
        { .source = "let f (o: option<i64>) = o.isNone",
          .parts = { R"((arm (case "Some" (wildcard)) (bool false)))" } },
        { .source = "let f (r: result<i64, str>) = r.isOk",
          .parts = { R"((arm (case "Ok" (wildcard)) (bool true)) (arm (case "Error" (wildcard)) (bool false)))" } },
        { .source = "let f (r: result<i64, str>) = r.isError",
          .parts = { R"((arm (case "Ok" (wildcard)) (bool false)))" } },
        { .source = "let f (os: list<option<i64>>) = os |> filter _.isSome",
          .parts = { "(lambda ", R"((case "Some" (wildcard)))" } },
        // A field of a record with such a name.
        { .source = "type T = { isSome: i64 }\nlet f (t: T) = t.isSome",
          .parts = { R"((field "isSome" (local 0)))" } },
    });
}

TEST_CASE("Lowering: conditions of fields and parts are checked where values are made")
{
    auto const shapeFor = [&](std::string_view rest) {
        return shapeOf(std::string { "type P = { x: i64 where self > 0; y: i64 }\n" } + std::string { rest });
    };
    constexpr auto Check = std::string_view { "(unit) (unreachable (marks (0 where))))" };
    CHECK(shapeFor("let f (n: i64) = { x = n; y = n }").contains(Check));
    CHECK(shapeFor("let f (p: P) = { p with x = 1 }").contains(Check));
    CHECK(!shapeFor("let f (p: P) = { p with y = 1 }").contains("where)))"));
    CHECK(shapeFor("let f (p: P) = p.x").contains("(notChecked)"));
    CHECK(shapeOf("type S = | A of i64 | B of (i64 where self > 0)\nlet f (n: i64) = B n").contains(Check));
    CHECK(shapeOf("type S = | A of i64 | B of (i64 where self > 0)\nlet f (n: i64) = A n")
              .contains("(notChecked)"));
}

TEST_CASE("Lowering: other modules")
{
    auto const modules = exportsOf({
        { .name = "Base",
          .source = "type Port = i64 where self > 0\ntype Inner<'a> = { port: Port; more: 'a }\n" },
        { .name = "Lib",
          .source = "import Base\n"
                    "type Shape = | Empty | Box of i64 * Base.Inner<str>\n"
                    "let same x = x\n"
                    "let biggest (x: 'a) (y: 'a) = if x < y then y else x\n"
                    "let limit = 3\n"
                    "let join (first: str) ...rest = first :: rest\n" },
    });
    CHECK(lastType("import Lib\nlet f = Lib.join", modules) == "str -> list<str> -> list<str>");
    auto const textOf = [&](std::string_view source) {
        return treeOf(source, "t.endo", endo::typedtree::FileKind::Script, modules);
    };
    auto const contains = [&](std::string_view source, std::vector<std::string_view> const& parts) {
        CAPTURE(source);
        auto const text = textOf(source);
        CAPTURE(text);
        for (auto const part: parts)
        {
            CAPTURE(part);
            CHECK(text.contains(part));
        }
    };
    // A type lists all others that it is made of, also those of modules that are not imported here.
    contains("import Lib\nlet f (s: Lib.Shape) = 1",
             { "(module \"Lib\")\n",
               "(record \"Base\" \"Inner\" 1\n      (field \"port\" ",
               "(union \"Lib\" \"Shape\" 0\n      (case \"Empty\")\n      (case \"Box\" (field \"\" " });
    contains(
        "import Lib\nlet s = Lib.Empty\nlet n = Lib.limit",
        { R"((case "Empty" )", R"((import "Lib" "limit" (type )", "(arity 0)", R"((import "Lib" "limit" )" });
    contains("import Lib\nlet a = Lib.same 1\nlet b = map Lib.same [1]\nlet c = Lib.biggest 1",
             { R"((callDirect (import "Lib" "same"))",
               "(arity 2) (generics (ordered)))",
               R"((partial (import "Lib" "biggest"))" });
    contains("import Lib\nlet a = Lib.join \"a\" \"b\" \"c\"",
             { R"((callDirect (import "Lib" "join"))", "(list " });
    // One entry for each line, and one name for a type in its own module.
    contains("import Lib\nimport Base\nlet p: Base.Port = Base.Port 1",
             { "(module \"Lib\")\n    (module \"Base\")", R"((callDirect (import "Base" "Port where"))" });
    CHECK(treeOf("type P = { x: i64 }\nlet f (p: P) = p.x", "Own.endo", endo::typedtree::FileKind::Module)
              .contains(R"((record "Own" "P" 0)"));
}

TEST_CASE("Lowering: an imported type is declared once, whatever its arguments are")
{
    auto const modules = exportsOf({
        { .name = "Lib",
          .source = "type Box<'t> = { x: 't }\n"
                    "type Tree<'t> = | Leaf | Node of 't * Tree<'t>\n"
                    "let same (b: Box<'t>) = b\n" },
    });
    auto const sources = std::to_array<std::pair<std::string_view, std::string_view>>({
        { "let f (a: Lib.Box<i64>) (b: Lib.Box<str>) = a.x", R"((record "Lib" "Box" 1)" },
        { "let f (a: Lib.Tree<i64>) (b: Lib.Tree<list<Lib.Tree<str>>>) = a", R"((union "Lib" "Tree" 1)" },
        { "let f (a: Lib.Box<i64>) = Lib.same a", R"((record "Lib" "Box" 1)" },
    });
    for (auto const& [source, declaration]: sources)
    {
        CAPTURE(source);
        auto const text = treeOf(
            std::format("import Lib\n{}", source), "t.endo", endo::typedtree::FileKind::Script, modules);
        CAPTURE(text);
        auto const first = text.find(declaration);
        REQUIRE(first != std::string::npos);
        CHECK(text.find(declaration, first + 1) == std::string::npos);
    }
}

TEST_CASE("Lowering: a value of another module that can change is read in its turn")
{
    auto const modules = exportsOf({
        { .name = "Lib",
          .source = "let mut count = 0\nlet limit = 3\n"
                    "let bump () =\n    count <- count + 1\n    count\n" },
    });
    auto const text = treeOf("import Lib\nlet add a b = a + b\nlet n = Lib.count |> add (Lib.bump ())",
                             "t.endo",
                             endo::typedtree::FileKind::Script,
                             modules);
    CAPTURE(text);
    auto const read = text.find(R"((import "Lib" "count" 0 @)");
    auto const bump = text.find(R"((callDirect (import "Lib" "bump"))");
    REQUIRE(read != std::string::npos);
    REQUIRE(bump != std::string::npos);
    CHECK(read < bump);
}

TEST_CASE("Lowering: conditions of types from other modules are checked where values are made")
{
    auto const modules = exportsOf({
        { .name = "Lib",
          .source = "type P = { x: i64 where self > 0 }\n"
                    "type Q = { x: i64 } where self.x > 0\n"
                    "type S = | A of i64 | B of (i64 where self > 0)\n"
                    "type R = { x: i64 }\n" },
    });

    struct Row
    {
        std::string_view source;
        std::string_view expected;
    };

    auto const rows = std::vector<Row> {
        { .source = "let f (): Lib.P = { x = 1 }", .expected = R"((callDirect (import "Lib" "P.x where"))" },
        { .source = "let f (): Lib.Q = { x = 1 }", .expected = R"((callDirect (import "Lib" "Q where"))" },
        { .source = "let f (q: Lib.Q) = { q with x = 1 }",
          .expected = R"((callDirect (import "Lib" "Q where"))" },
        { .source = "let f () = Lib.B 1", .expected = R"((callDirect (import "Lib" "S.B.0 where"))" },
        { .source = "let f () = Lib.A 1", .expected = "(captures) (notChecked)" },
        { .source = "let f (): Lib.R = { x = 1 }", .expected = "(captures) (notChecked)" },
        { .source = "let f (p: Lib.P) = p.x", .expected = "(captures) (notChecked)" },
    };
    for (auto const& [source, expected]: rows)
    {
        CAPTURE(source);
        auto const text = treeOf(
            std::format("import Lib\n{}", source), "t.endo", endo::typedtree::FileKind::Script, modules);
        CAPTURE(text);
        CHECK(text.contains(expected));
    }
}

TEST_CASE("Lowering: arithmetic of sizes and times")
{
    checkSamples({
        { .source = "let f (a: Size) (b: Size) = a + b",
          .parts = { R"x((record ("bytes") (arith add (marks (0 overflow)) (field "bytes" (local 0)) (field "bytes" (local 1)))))x" } },
        { .source = "let f (a: TimeSpan) (b: TimeSpan) = a - b",
          .parts = { R"x((record ("milliseconds") (arith sub (marks (0 overflow)) (field "milliseconds" (local 0)))x" } },
        { .source = "let f (n: i64) (a: Size) = n * a",
          .parts = { R"x((arith mul (marks (0 overflow)) (local 0) (field "bytes" (local 1))))x" } },
        { .source = "let f (a: Size) (n: i64) = a / n",
          .parts = { R"x((arith div (marks (0 overflow) (1 divisionByZero)) (field "bytes" (local 0)) (local 1)))x" } },
        { .source = "println (5MB + 1KB)", .parts = { R"x((record ("bytes") (arith add )x" } },
    });
}

TEST_CASE("Lowering: names of a pattern at the top level keep their numbers")
{
    checkSamples({
        { .source = "let ((a, b) as c) = (1, \"x\")",
          .parts = { R"((value 0 "a" (type 0)", R"((value 1 "b" (type 1)", R"((value 2 "c" (type 2)" } },
        { .source = "let (a as b) = 5",
          .parts = { R"((value 0 "a")",
                     R"((value 1 "b")",
                     "(initTopLevel 0 (local 1))",
                     "(initTopLevel 1 (local 0))" } },
        { .source = "let ((a, b) as c, d) = ((\"x\", \"y\"), \"z\")\nprintln d",
          .parts = { R"((value 0 "a")",
                     R"((value 1 "b")",
                     R"((value 2 "c")",
                     R"((value 3 "d")",
                     "(topLevel 3 (typeArgs))" } },
    });
}

TEST_CASE("Lowering: a case pattern in a 'let' at the top level")
{
    // The pattern has a target of its own, the case.
    checkSamples({
        { .source = "type W = | W of i64\nlet mk = W 5\nlet (W n) = mk",
          .parts = { R"((value 1 "n")",
                     R"((match (topLevel 0 (typeArgs)) (arm (case "W" (bind 0 "n")))",
                     "(initTopLevel 1 (local 0))" } },
        { .source = "type W = | W of i64\nlet mk = W 5\nlet (a, W b) = (1, mk)",
          .parts = { R"((value 1 "a")", R"((value 2 "b")", R"((case "W" (bind 1 "b")))" } },
        { .source = "type W = | W of i64 * str\nlet mk = W (5, \"x\")\nlet (W (n, s)) = mk\nprintln s",
          .parts = { R"((case "W" (bind 0 "n") (bind 1 "s")))", R"((value 2 "s")" } },
        // Only a name can be exported.
        { .source = "type W = | W of i64\nlet mk = W 5\nlet export (W n) = mk",
          .parts = { "'export' needs a name, not a pattern" } },
    });
}

TEST_CASE("Lowering: an exported value of any type is a text in the environment")
{
    auto const types = std::to_array<std::pair<std::string_view, std::string_view>>({
        { "i8", "42" },
        { "i16", "42" },
        { "i32", "42" },
        { "i64", "42" },
        { "u8", "42" },
        { "u16", "42" },
        { "u32", "42" },
        { "u64", "42" },
        { "bigint", "42" },
        { "f32", "1.5" },
        { "f64", "1.5" },
        { "bool", "true" },
        { "Port", "Port 80" },
    });
    for (auto const& [type, value]: types)
    {
        CAPTURE(type);
        auto const shape =
            shapeOf(std::format("type Port = i64 where self > 0\nlet export X: {} = {}", type, value));
        CAPTURE(shape);
        CHECK(shape.contains(
            R"((callDirect (builtin "Env.set") (typeArgs) (string "X") (callDirect (builtin "toText") )"));
        // The condition of the type is a function in front of it.
        CHECK(shape.contains(R"((topLevel 1 (typeArgs))))"));
        CHECK(shape.contains(R"((value 1 "X" (type )"));
    }
    checkSamples({
        // A text is one already.
        { .source = "let export X = \"a\"",
          .parts = { R"((callDirect (builtin "Env.set") (typeArgs) (string "X") (topLevel 0 (typeArgs))))" } },
        { .source = "let export X = 42\nlet y = X + 1",
          .parts = { "(arith add (marks (0 overflow)) (topLevel 0 (typeArgs)) (int 1))" } },
    });
}

TEST_CASE("Lowering: an assignment to an exported variable changes the environment")
{
    constexpr auto Assignment = std::string_view {
        R"((block (cleanup) (assign (topLevel 0) (int 7)) (callDirect (builtin "Env.set") )"
    };
    constexpr auto AsText = std::string_view {
        R"((typeArgs) (string "X") (callDirect (builtin "toText") (typeArgs 0) (topLevel 0 (typeArgs)))))"
    };

    struct Row
    {
        std::string_view source;
        bool isTail; ///< Whether nothing remains to be done in a function behind the assignment.
    };

    auto const rows = std::to_array<Row>({
        { .source = "X <- 7", .isTail = false },
        { .source = "let f () = X <- 7", .isTail = true },
        { .source = "let f () =\n    X <- 7\n    1", .isTail = false },
        { .source = "let f = fun (n: i64) -> X <- 7", .isTail = true },
        { .source = "for i in 1..3 do\n    X <- 7", .isTail = false },
        { .source = "while X < 3 do\n    X <- 7", .isTail = false },
        { .source = "if X > 3 then X <- 7", .isTail = false },
        { .source = "match X with\n| 1 -> X <- 7\n| _ -> ()", .isTail = false },
        { .source = "let f (g: unit -> unit) = g ()\nf (fun () -> X <- 7)", .isTail = true },
        { .source = "try\n    println 1\nfinally X <- 7", .isTail = false },
    });
    for (auto const& [source, isTail]: rows)
    {
        CAPTURE(source);
        auto const shape = shapeOf(std::format("let export mut X = 1\n{}", source));
        CAPTURE(shape);
        CHECK(shape.contains(std::format("{}{}{}", Assignment, isTail ? "tail " : "", AsText)));
    }

    checkSamples({
        // The value is computed first, and a text stays as it is.
        { .source = "let export mut X = \"a\"\nlet next () = \"b\"\nX <- next ()",
          .parts = { R"((block (cleanup) (assign (topLevel 0) (callDirect (topLevel 1) (typeArgs) (unit))) )"
                     R"((callDirect (builtin "Env.set") (typeArgs) (string "X") (topLevel 0 (typeArgs)))))" } },
        // Other files and programs know it without its module.
        { .source = "module M =\n    let export mut X = \"a\"\n    let f () =\n        X <- \"b\"\n        1",
          .parts = { R"((assign (topLevel 0) (string "b")) (callDirect (builtin "Env.set") (typeArgs) (string "X") )" } },
        { .source = "module M =\n    let export mut X = \"a\"\nM.X <- \"b\"",
          .parts = { R"((assign (topLevel 0) (string "b")) (callDirect (builtin "Env.set") (typeArgs) (string "X") )" } },
        // Any other variable is only assigned.
        { .source = "let mut x = 1\nx <- 2",
          .parts = { "(initTopLevel 0 (int 1)) (assign (topLevel 0) (int 2)))" } },
        { .source = "let export mut X = 1\nlet f () =\n    let mut X = 2\n    X <- 3\n    X",
          .parts = { "(assign (local 1) (int 3)) (local 1)" } },
    });
}

TEST_CASE("Lowering: a sample without parts checks nothing")
{
    CHECK_FALSE(missingParts({ { .source = "let x = 1", .parts = {} } }).empty());
    CHECK(missingParts({ { .source = "let x = 1", .parts = { "(int 1)" } } }).empty());
}
