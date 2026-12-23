// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>
#include <vector>

#include <frontend/check/TestInference.hpp>
#include <frontend/check/TestLowering.hpp>

/// Records, unions and patterns in the typed tree.
using namespace endo::frontend;
using namespace endo::frontend::testing;

namespace
{

/// Checks that the text of the tree of each source has its parts, with types and places.
void checkTexts(std::vector<Sample> const& samples)
{
    for (auto const& sample: samples)
    {
        CAPTURE(sample.source);
        auto const text = treeOf(sample.source);
        CAPTURE(text);
        for (auto const part: sample.parts)
        {
            CAPTURE(part);
            CHECK(text.contains(part));
        }
    }
}

} // namespace

TEST_CASE("Lowering: declarations of types")
{
    checkTexts({
        { "type P = { x: i64; name: str }",
          { "(record \"\" \"P\" 0\n    (field \"x\" ", "\n    (field \"name\" " } },
        { "type S =\n    | A\n    | B of i64\n    | C of x: i64 * y: str",
          { "(union \"\" \"S\" 0\n    (case \"A\")\n    (case \"B\" (field \"\" ",
            "(case \"C\" (field \"x\" " } },
        { "type Pair<'a, 'b> = { second: 'b; first: 'a }",
          { "(0 (var 1))",
            "(1 (var 0))",
            "(record \"\" \"Pair\" 2\n    (field \"second\" 0)\n    (field \"first\" 1))" } },
        // A type with a condition is its base type.
        { "type Port = i64 where self > 0\ntype H = { port: Port; all: list<Port> }",
          { "(0 i64)", "(1 (list 0))", "(field \"port\" 0)", "(field \"all\" 1)" } },
        { "type Few<'a> = list<'a> where true\ntype H = { ports: Few<Few<str>> }",
          { "(0 str)", "(1 (list 0))", "(2 (list 1))", "(field \"ports\" 2)" } },
        { "module M =\n    type P = { x: i64 }\nlet f (p: M.P) = p.x",
          { "(named \"\" \"M.P\")", "(record \"\" \"M.P\" 0" } },
        // The fields can use built-in records.
        { "type H = { size: Size }", { "(record \"builtin\" \"Size\" 0", "(field \"size\" " } },
        // Types that use each other.
        { "type A = | A of B\ntype B = | None2 | B of A",
          { "(union \"\" \"A\" 0\n    (case \"A\" (field \"\" ", "(union \"\" \"B\" 0" } },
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
        { literal, { "(initTopLevel 0 (record (\"y\" \"x\") (int 1) (int 2)))" } },
        { copy, { "(updateRecord (\"y\") (local 0) (int 3))" } },
        { field, { "(arith add (marks (0 overflow)) (field \"x\" (local 0)) (field \"y\" (local 0)))" } },
        { "let f (e: Error) = e.message", { "(field \"message\" (local 0))" } },
        { "let m = { bits = 420 }", { "(record (\"bits\") (int 420))" } },
        // A field that holds a function.
        { "type T = { run: i64 -> i64 }\nlet f (t: T) = t.run 3",
          { "(callIndirect tail (field \"run\" (local 0)) (int 3))" } },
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
        { plain, { "(initTopLevel 0 (case \"Empty\"))" } },
        { one, { "(initTopLevel 0 (case \"Circle\" (float 1.0)))" } },
        { several, { "(initTopLevel 0 (case \"Rect\" (int 1) (int 2)))" } },
        { pair,
          { "(match (local 0) (arm (tuple (bind 1 \"\") (bind 2 \"\")) (case \"Rect\" (local 1) (local "
            "2))))" } },
        { asValue, { "(lambda (params (0 \"\" 0)) (captures) (notChecked) (case \"Circle\" (local 0)))" } },
        { pairValue, { "(match (local 0) (arm (tuple (bind 1 \"\") (bind 2 \"\")) (case \"Rect\"" } },
        { piped, { "(initTopLevel 0 (case \"Circle\" (float 1.0)))" } },
        { "let x = Some 1", { "(case \"Some\" (int 1))" } },
        { "let x: option<i64> = None", { "(case \"None\")" } },
        { "let x: result<i64, str> = Ok 1", { "(case \"Ok\" (int 1))" } },
        { "let x: result<i64, str> = Error \"no\"", { "(case \"Error\" (string \"no\"))" } },
        { "let x = Some (1, 2)", { "(case \"Some\" (tuple (int 1) (int 2)))" } },
        { "let xs = map Some [1]", { "(case \"Some\" (local 0))" } },
    });
}

TEST_CASE("Lowering: patterns")
{
    checkSamples({
        { "let f (x: i64) =\n    match x with\n    | 1 | -2 -> 3\n    | n when n > 5 -> n\n    | _ -> 0",
          { "(match (local 0) (arm (or (literal 1) (literal -2)) (int 3))",
            "(arm (bind 1 \"n\") (guard (compare gt (local 1) (int 5))) (local 1))",
            "(arm (wildcard) (int 0))" } },
        { "let f x =\n    match x with\n    | \"a\" -> true\n    | _ -> false", { "(literal \"a\")" } },
        { "let f x =\n    match x with\n    | true -> 1\n    | false -> 2",
          { "(literal true)", "(literal false)" } },
        { "let f x =\n    match x with\n    | 1.5 -> 1\n    | _ -> 2", { "(literal 1.5)" } },
        { "let f x =\n    match x with\n    | 0x10 -> 1\n    | _ -> 2", { "(literal 16)" } },
        { "let f (s: Size) =\n    match s with\n    | 1KB -> 1\n    | _ -> 2",
          { "(record (\"bytes\") (literal 1024))" } },
        { "let f xs =\n    match xs with\n    | [] -> 0\n    | [a; _] -> a\n    | a :: _ as all -> all[0] + "
          "a",
          { "(arm (list) (int 0))",
            "(arm (list (bind 1 \"a\") (wildcard)) (local 1))",
            "(as ",
            "(cons (bind " } },
        // Both alternatives give the same local.
        { "let f (o: result<i64, i64>) =\n    match o with\n    | Ok n | Error n -> n",
          { "(or (case \"Ok\" (bind 1 \"n\")) (case \"Error\" (bind 1 \"n\")))", "(local 1)" } },
        { "type S = | C of i64 * str | D\nlet f s =\n    match s with\n    | C _ -> 1\n    | D -> 2",
          { "(case \"C\" (wildcard) (wildcard))" } },
        { "type S = | C of i64 * str | D\nlet f s =\n    match s with\n    | C (n, _) -> n\n    | D -> 2",
          { "(case \"C\" (bind 1 \"n\") (wildcard))" } },
        { "let f (o: option<(i64, str)>) =\n    match o with\n    | Some (n, _) -> n\n    | None -> 2",
          { "(case \"Some\" (tuple (bind 1 \"n\") (wildcard)))", "(case \"None\")" } },
        { "type P = { x: i64; y: i64 }\nlet f p =\n    match p with\n    | { x = 0; y } -> y\n    | { y = 1; "
          "_ } -> 2\n    | _ -> 3",
          { "(record (\"x\" \"y\") (literal 0) (bind 1 \"y\"))", "(record (\"y\") (literal 1))" } },
        // A call at the end of an arm.
        { "let rec f (xs: list<i64>): i64 =\n    match xs with\n    | [] -> 0\n    | _ :: rest -> f rest",
          { "(callDirect (topLevel 0) tail (typeArgs) (local 1))" } },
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
        { parameter, { "(match (local 0) (arm (record (\"x\") (bind 1 \"x\")) (local 1)))" } },
        { inLet,
          { "(let 2 \"n\" (match (local 1) (arm (case \"W\" (bind 3 \"n\") (wildcard)) (local 3))))" } },
        { top,
          { "(arm (record (\"x\" \"y\") (bind 0 \"a\") (bind 1 \"b\")) (block (cleanup) (initTopLevel 0" } },
        { lambda, { "(arm (case \"W\" (bind 1 \"n\") (wildcard)) (local 1))" } },
        { loop, { "(forList 1 \"\" (local 0) (match (local 1) (arm (record (\"x\") (bind 2 \"x\"))" } },
        { choice, { "(let 2 \"n\"", "(or (case \"Ok\" (bind 3 \"n\")) (case \"Error\" (bind 3 \"n\")))" } },
        { topChoice, { "(or (case \"Ok\" (bind 0 \"n\")) (case \"Error\" (bind 0 \"n\")))" } },
    });
}

TEST_CASE("Lowering: which case an option or result is")
{
    checkSamples({
        { "let f (o: option<i64>) = o.isSome",
          { "(match (local 0) (arm (case \"Some\" (wildcard)) (bool true)) (arm (case \"None\") (bool "
            "false)))" } },
        { "let f (o: option<i64>) = o.isNone", { "(arm (case \"Some\" (wildcard)) (bool false))" } },
        { "let f (r: result<i64, str>) = r.isOk",
          { "(arm (case \"Ok\" (wildcard)) (bool true)) (arm (case \"Error\" (wildcard)) (bool false))" } },
        { "let f (r: result<i64, str>) = r.isError", { "(arm (case \"Ok\" (wildcard)) (bool false))" } },
        { "let f (os: list<option<i64>>) = os |> filter _.isSome",
          { "(lambda ", "(case \"Some\" (wildcard))" } },
        // A field of a record with such a name.
        { "type T = { isSome: i64 }\nlet f (t: T) = t.isSome", { "(field \"isSome\" (local 0))" } },
    });
}

TEST_CASE("Lowering: conditions of types are noted where values are made")
{
    auto const notChecked = [&](std::string_view rest) {
        return shapeOf(std::string { "type P = { x: i64 where self > 0; y: i64 }\n" } + std::string { rest });
    };
    CHECK(notChecked("let f (n: i64) = { x = n; y = n }").contains("(notChecked \"where\")"));
    CHECK(notChecked("let f (p: P) = { p with x = 1 }").contains("(notChecked \"where\")"));
    CHECK(notChecked("let f (p: P) = p.x").contains("(notChecked)"));
    CHECK(shapeOf("type S = | A of i64 | B of (i64 where self > 0)\nlet f (n: i64) = B n")
              .contains("(notChecked \"where\")"));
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
    contains("import Lib\nlet s = Lib.Empty\nlet n = Lib.limit",
             { "(case \"Empty\" ",
               "(import \"Lib\" \"limit\" (type ",
               "(arity 0)",
               "(import \"Lib\" \"limit\" " });
    contains("import Lib\nlet a = Lib.same 1\nlet b = map Lib.same [1]\nlet c = Lib.biggest 1",
             { "(callDirect (import \"Lib\" \"same\")",
               "(arity 2) (generics (ordered)))",
               "(partial (import \"Lib\" \"biggest\")" });
    contains("import Lib\nlet a = Lib.join \"a\" \"b\" \"c\"",
             { "(callDirect (import \"Lib\" \"join\")", "(list " });
    // One entry for each line, and one name for a type in its own module.
    contains("import Lib\nimport Base\nlet p: Base.Port = Base.Port 1",
             { "(module \"Lib\")\n    (module \"Base\")", "(notChecked \"where\")" });
    CHECK(treeOf("type P = { x: i64 }\nlet f (p: P) = p.x", "Own.endo", endo::typedtree::FileKind::Module)
              .contains("(record \"Own\" \"P\" 0"));
}
