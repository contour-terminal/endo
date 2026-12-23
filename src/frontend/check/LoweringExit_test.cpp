// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>

#include <frontend/check/TestInference.hpp>
#include <frontend/check/TestLowering.hpp>

/// What leaves a function early, and what is closed then, in the typed tree.
using namespace endo::frontend;
using namespace endo::frontend::testing;

TEST_CASE("Lowering: '?'")
{
    checkSamples({
        { "let f (o: option<i64>): option<str> =\n    let n = o?\n    Some (toText n)",
          { "(let 1 \"n\" (match (local 0) (arm (case \"Some\" (bind 2 \"\")) (local 2)) (arm (case "
            "\"None\") "
            "(exitWith function (case \"None\")))))" } },
        { "let f (r: result<i64, str>): result<unit, str> =\n    println (r?)\n    Ok ()",
          { "(arm (case \"Ok\" (bind 1 \"\")) (local 1)) (arm (case \"Error\" (bind 2 \"\")) (exitWith "
            "function "
            "(case \"Error\" (local 2))))" } },
        // A lambda is a function of its own, and gives its own type.
        { "let f = map (fun (o: option<i64>) -> Some (o? + 1))", { "(exitWith function (case \"None\"))" } },
        { "let f (os: list<option<i64>>) = os |> map (Some (_?))", {} },
        // The script ends.
        { "let r: result<i64, str> = Ok 1\nprintln (r?)",
          { "(exitWith function (case \"Error\" (local 1)))" } },
    });
    // The value of the exit has the type of the function, not that of the operand.
    auto const text = treeOf("let f (o: option<i64>): option<str> =\n    let n = o?\n    Some (toText n)");
    CHECK(text.contains("(3 (option 2))"));
    CHECK(text.contains("(exitWith function 0 @2:13-2:15\n              (case \"None\" 3 @2:13-2:15)"));
}

TEST_CASE("Lowering: '?|' and '?.'")
{
    checkSamples({
        { "let f (o: option<i64>) = o ?| 1",
          { "(match (local 0) (arm (case \"Some\" (bind 1 \"\")) (local 1)) (arm (case \"None\") (int "
            "1)))" } },
        { "let f (r: result<i64, str>) = r ?| 1", { "(arm (case \"Error\" (wildcard)) (int 1))" } },
        { "let rec f (o: option<i64>): i64 = o ?| f None",
          { "(callDirect (topLevel 0) tail (typeArgs) (case \"None\"))" } },
        { "type P = { x: i64 }\nlet f (o: option<P>) = o?.x",
          { "(arm (case \"Some\" (bind 1 \"\")) (case \"Some\" (field \"x\" (local 1)))) (arm (case "
            "\"None\") "
            "(case \"None\"))" } },
        // A field that is an option itself is not wrapped again.
        { "type P = { x: option<i64> }\nlet f (o: option<P>) = o?.x",
          { "(arm (case \"Some\" (bind 1 \"\")) (field \"x\" (local 1)))" } },
        { "type B<'a> = { x: 'a }\nlet f (o: option<B<option<i64>>>) = o?.x",
          { "(arm (case \"Some\" (bind 1 \"\")) (field \"x\" (local 1)))" } },
        { "type B<'a> = { x: 'a }\nlet f (o: option<B<i64>>) = o?.x",
          { "(arm (case \"Some\" (bind 1 \"\")) (case \"Some\" (field \"x\" (local 1))))" } },
        // Functions behind the dot.
        { "let f (o: option<list<i64>>) = o?.length",
          { "(case \"Some\" (callDirect (builtin \"length\") (typeArgs 0) (local 1)))" } },
        { "let f (o: option<list<i64>>) = o?.head",
          { "(arm (case \"Some\" (bind 1 \"\")) (callDirect (builtin \"head\")" } },
        { "let f (o: option<(i64, str)>) = o?.0", { "(case \"Some\" (match (local 1) (arm (tuple " } },
        { "let f (o: option<ref<i64>>) = o?.value", { "(case \"Some\" (readRef (local 1)))" } },
        { "type P = { x: option<i64> }\ntype Q = { p: option<P> }\nlet f (o: option<Q>) = o?.p?.x",
          { "(match (match (local 0) " } },
    });
}

TEST_CASE("Lowering: 'try' and 'finally'")
{
    checkSamples({
        // The body gives a result itself: its value is taken out.
        { "let f (r: result<i64, str>) =\n    try r with\n    | Error _ -> 0",
          { "(tryWith 0 (catches ",
            "(match (local 0) (arm (case \"Ok\" (bind 1 \"\")) (local 1)) (arm (case \"Error\" (bind 2 "
            "\"\")) "
            "(exitWith (try 0) (case \"Error\" (local 2)))))",
            "(arm (case \"Error\" (wildcard)) (int 0))" } },
        { "let f (o: option<i64>) =\n    try o? + 1 with\n    | None -> 0",
          { "(exitWith (try 0) (case \"None\"))", "(arm (case \"None\") (int 0))" } },
        // Each has a number, and a handler leaves past its own.
        { "let f (a: option<i64>) (b: option<i64>): option<i64> =\n"
          "    let x =\n"
          "        try\n"
          "            try a? + 1 with\n"
          "            | None -> b?\n"
          "        with\n"
          "        | None -> a?\n"
          "    Some x",
          { "(tryWith 0 ",
            "(tryWith 1 ",
            "(exitWith (try 1) ",
            "(exitWith (try 0) ",
            "(exitWith function " } },
        // Nothing in the body is a tail call, but a call in a handler is.
        { "let rec f (o: option<i64>): i64 =\n    try f (Some (o?)) with\n    | None -> f o",
          { "(callDirect (topLevel 0) (typeArgs) (case \"Some\"",
            "(callDirect (topLevel 0) tail (typeArgs) (local 0))" } },
        { "let rec f (n: i64): i64 =\n    try f n\n    finally println \"x\"",
          { "(tryFinally (callDirect (topLevel 0) (typeArgs) (local 0)) (callDirect (builtin "
            "\"println\")" } },
        // An exit in a lambda inside a 'try' leaves only the lambda.
        { "let f (o: option<i64>) =\n    try length (map (fun (p: option<i64>) -> Some (p?)) [o]) + o? "
          "with\n    | None -> 0",
          { "(exitWith function (case \"None\"))", "(exitWith (try 0) (case \"None\"))" } },
    });
}

TEST_CASE("Lowering: what is closed")
{
    checkSamples({
        { "let f (path: str): result<i64, str> =\n"
          "    let use a = (File.open path \"r\")?\n"
          "    let use b = (File.open path \"r\")?\n"
          "    Ok 1",
          { "(block (cleanup (1 (builtin \"File.close\")) (4 (builtin \"File.close\"))) (let 1 \"a\"" } },
        // Nothing is a tail call inside.
        { "let rec f (path: str): result<i64, str> =\n    let use a = (File.open path \"r\")?\n    f path",
          { "(callDirect (topLevel 0) (typeArgs) (local 0))" } },
        { "let rec f (path: str): i64 =\n    match File.open path \"r\" with\n    | Ok a -> f path\n    | "
          "Error _ -> f path",
          { "(block (cleanup (1 (builtin \"File.close\"))) (callDirect (topLevel 0) (typeArgs) (local 0)))",
            "(arm (case \"Error\" (wildcard)) (callDirect (topLevel 0) tail (typeArgs) (local 0)))" } },
        // A block is not put into another one.
        { "let f (path: str): i64 =\n"
          "    match File.open path \"r\" with\n"
          "    | Ok a ->\n"
          "        println 1\n"
          "        2\n"
          "    | Error _ -> 0",
          { "(block (cleanup (1 (builtin \"File.close\"))) (callDirect (builtin \"println\")" } },
        { "let f (path: str): result<i64, str> =\n    let use _ = (File.open path \"r\")?\n    Ok 1",
          { "(block (cleanup (1 (builtin \"File.close\"))) (let 1 \"\"" } },
        { "let f (path: str): result<i64, str> =\n    let manual a = (File.open path \"r\")?\n    File.close "
          "a\n    Ok 1",
          { "(block (cleanup) (let 1 \"a\"" } },
        { "let use a = (File.open \"a\" \"r\")?\nlet n = 1\nlet use b = (File.open \"b\" \"r\")?",
          { "(main (notChecked) (cleanup (0 (builtin \"File.close\")) (2 (builtin \"File.close\")))" } },
        // The last statement binds a name.
        { "let f (path: str): unit =\n    match File.open path \"r\" with\n    | Ok a -> ()\n    | Error _ "
          "-> ()",
          { "(block (cleanup (1 (builtin \"File.close\"))) (unit))" } },
    });
    CHECK(treeOf("let use _ = (File.open \"a\" \"r\")?")
              .contains("not supported yet: 'let use' without a name"));
    CHECK(treeOf("let use a = (File.open \"a\" \"r\") ?| (File.open \"b\" \"r\")?",
                 "M.endo",
                 endo::typedtree::FileKind::Module)
              .contains("'?'"));
}
