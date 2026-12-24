// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <format>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/check/TestInference.hpp>
#include <frontend/check/TestLowering.hpp>

/// What leaves a function early, and what is closed then, in the typed tree.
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

TEST_CASE("Lowering: '?'")
{
    checkSamples({
        { .source = "let f (o: option<i64>): option<str> =\n    let n = o?\n    Some (toText n)",
          .parts = { R"((let 1 "n" (match (local 0) (arm (case "Some" (bind 2 "")) (local 2)) (arm (case )"
                     R"("None") )"
                     R"((exitWith function (case "None"))))))" } },
        { .source = "let f (r: result<i64, str>): result<unit, str> =\n    println (r?)\n    Ok ()",
          .parts = { R"((arm (case "Ok" (bind 1 "")) (local 1)) (arm (case "Error" (bind 2 "")) (exitWith )"
                     "function "
                     R"((case "Error" (local 2)))))" } },
        // A lambda is a function of its own, and gives its own type.
        { .source = "let f = map (fun (o: option<i64>) -> Some (o? + 1))",
          .parts = { R"((exitWith function (case "None")))" } },
        // So is one that is made for `_`, whatever the function or 'try' around it gives.
        { .source = "let f (os: list<option<i64>>): i64 =\n    let r = os |> map (_? |> Some)\n    length r",
          .parts = { R"((lambda (params (2 "" 1)) (captures) (notChecked) (case "Some" (match (local 2))",
                     R"((exitWith function (case "None")))" } },
        { .source = "let f (os: list<option<i64>>): result<str, i64> =\n"
                    "    let r = os |> map (_? |> Some)\n"
                    "    Error (length r)",
          .parts = { R"((exitWith function (case "None")))" } },
        { .source = "let f (os: list<option<i64>>) (o: option<i64>): i64 =\n"
                    "    try\n"
                    "        length (os |> map (_? |> Some)) + o?\n"
                    "    with\n"
                    "    | None -> 0",
          .parts = { R"((exitWith function (case "None")))", R"((exitWith (try 0) (case "None")))" } },
        { .source = "let r = [Some 1; None] |> map (_? |> Some)",
          .parts = { R"((exitWith function (case "None")))" } },
        // The script ends.
        { .source = "let r: result<i64, str> = Ok 1\nprintln (r?)",
          .parts = { R"((exitWith function (case "Error" (local 1))))" } },
    });
    // The value of the exit has the type of the function, not that of the operand.
    auto const text = treeOf("let f (o: option<i64>): option<str> =\n    let n = o?\n    Some (toText n)");
    CHECK(text.contains("(3 (option 2))"));
    CHECK(text.contains("(exitWith function 0 @2:13-2:15\n              (case \"None\" 3 @2:13-2:15)"));
}

TEST_CASE("Lowering: '?|' and '?.'")
{
    checkSamples({
        { .source = "let f (o: option<i64>) = o ?| 1",
          .parts = { R"((match (local 0) (arm (case "Some" (bind 1 "")) (local 1)) (arm (case "None") (int )"
                     "1)))" } },
        { .source = "let f (r: result<i64, str>) = r ?| 1",
          .parts = { R"((arm (case "Error" (wildcard)) (int 1)))" } },
        { .source = "let rec f (o: option<i64>): i64 = o ?| f None",
          .parts = { R"((callDirect (topLevel 0) tail (typeArgs) (case "None")))" } },
        { .source = "type P = { x: i64 }\nlet f (o: option<P>) = o?.x",
          .parts = { R"((arm (case "Some" (bind 1 "")) (case "Some" (field "x" (local 1)))) (arm (case )"
                     R"("None") )"
                     R"((case "None")))" } },
        // A field that is an option itself is not wrapped again.
        { .source = "type P = { x: option<i64> }\nlet f (o: option<P>) = o?.x",
          .parts = { R"((arm (case "Some" (bind 1 "")) (field "x" (local 1))))" } },
        { .source = "type B<'a> = { x: 'a }\nlet f (o: option<B<option<i64>>>) = o?.x",
          .parts = { R"((arm (case "Some" (bind 1 "")) (field "x" (local 1))))" } },
        { .source = "type B<'a> = { x: 'a }\nlet f (o: option<B<i64>>) = o?.x",
          .parts = { R"((arm (case "Some" (bind 1 "")) (case "Some" (field "x" (local 1)))))" } },
        // Functions behind the dot.
        { .source = "let f (o: option<list<i64>>) = o?.length",
          .parts = { R"((case "Some" (callDirect (builtin "length") (typeArgs 0) (local 1))))" } },
        { .source = "let f (o: option<list<i64>>) = o?.head",
          .parts = { R"((arm (case "Some" (bind 1 "")) (callDirect (builtin "head"))" } },
        { .source = "let f (o: option<(i64, str)>) = o?.0",
          .parts = { R"((case "Some" (match (local 1) (arm (tuple )" } },
        { .source = "let f (o: option<ref<i64>>) = o?.value",
          .parts = { R"((case "Some" (readRef (local 1))))" } },
        { .source = "type P = { x: option<i64> }\ntype Q = { p: option<P> }\nlet f (o: option<Q>) = o?.p?.x",
          .parts = { "(match (match (local 0) " } },
    });
}

TEST_CASE("Lowering: 'try' and 'finally'")
{
    checkSamples({
        // The body gives a result itself: its value is taken out.
        { .source = "let f (r: result<i64, str>) =\n    try r with\n    | Error _ -> 0",
          .parts = { "(tryWith 0 (catches ",
                     R"((match (local 0) (arm (case "Ok" (bind 1 "")) (local 1)) (arm (case "Error" (bind 2 )"
                     R"("")) )"
                     R"((exitWith (try 0) (case "Error" (local 2))))))",
                     R"((arm (case "Error" (wildcard)) (int 0)))" } },
        { .source = "let f (o: option<i64>) =\n    try o? + 1 with\n    | None -> 0",
          .parts = { R"((exitWith (try 0) (case "None")))", R"((arm (case "None") (int 0)))" } },
        // Each has a number, and a handler leaves past its own.
        { .source = "let f (a: option<i64>) (b: option<i64>): option<i64> =\n"
                    "    let x =\n"
                    "        try\n"
                    "            try a? + 1 with\n"
                    "            | None -> b?\n"
                    "        with\n"
                    "        | None -> a?\n"
                    "    Some x",
          .parts = { "(tryWith 0 ",
                     "(tryWith 1 ",
                     "(exitWith (try 1) ",
                     "(exitWith (try 0) ",
                     "(exitWith function " } },
        // Nothing in the body is a tail call, but a call in a handler is.
        { .source = "let rec f (o: option<i64>): i64 =\n    try f (Some (o?)) with\n    | None -> f o",
          .parts = { R"((callDirect (topLevel 0) (typeArgs) (case "Some")",
                     "(callDirect (topLevel 0) tail (typeArgs) (local 0))" } },
        { .source = "let rec f (n: i64): i64 =\n    try f n\n    finally println \"x\"",
          .parts = { "(tryFinally (callDirect (topLevel 0) (typeArgs) (local 0)) (callDirect (builtin "
                     R"("println"))" } },
        // An exit in a lambda inside a 'try' leaves only the lambda.
        { .source =
              "let f (o: option<i64>) =\n    try length (map (fun (p: option<i64>) -> Some (p?)) [o]) + o? "
              "with\n    | None -> 0",
          .parts = { R"((exitWith function (case "None")))", R"((exitWith (try 0) (case "None")))" } },
    });
}

TEST_CASE("Lowering: 'let use' without a name at the top level")
{
    checkSamples({
        // It has a number like the others, since the tree closes by number.
        { .source = "let a = 1\nlet use _ = (File.open \"a\" \"r\")?\nlet b = a\nlet use _ = (File.open "
                    "\"b\" \"r\")?",
          .parts = { R"((value 1 "" private (type 1))",
                     R"((value 2 "b" (type 0))",
                     R"((value 3 "" private (type 1))",
                     R"((cleanup (1 (builtin "File.close")) (3 (builtin "File.close"))))",
                     "(initTopLevel 1 (match" } },
        { .source = "module M =\n    let use _ = (File.open \"a\" \"r\")?\n    let use _ = (File.open \"b\" "
                    "\"r\")?",
          .parts = { R"((value 0 "" private (type 0)", R"((value 1 "" private (type 0))" } },
    });
}

TEST_CASE("Lowering: what is closed")
{
    checkSamples({
        { .source = "let f (path: str): result<i64, str> =\n"
                    "    let use a = (File.open path \"r\")?\n"
                    "    let use b = (File.open path \"r\")?\n"
                    "    Ok 1",
          .parts = { R"((block (cleanup (1 (builtin "File.close")) (4 (builtin "File.close"))) (let 1 "a")" } },
        // Nothing is a tail call inside.
        { .source = "let rec f (path: str): result<i64, str> =\n    let use a = (File.open path \"r\")?\n    "
                    "f path",
          .parts = { "(callDirect (topLevel 0) (typeArgs) (local 0))" } },
        { .source = "let rec f (path: str): i64 =\n    match File.open path \"r\" with\n    | Ok a -> f "
                    "path\n    | "
                    "Error _ -> f path",
          .parts = { R"((block (cleanup (1 (builtin "File.close"))) (callDirect (topLevel 0) (typeArgs) (local 0))))",
                     R"((arm (case "Error" (wildcard)) (callDirect (topLevel 0) tail (typeArgs) (local 0))))" } },
        // A block is not put into another one.
        { .source = "let f (path: str): i64 =\n"
                    "    match File.open path \"r\" with\n"
                    "    | Ok a ->\n"
                    "        println 1\n"
                    "        2\n"
                    "    | Error _ -> 0",
          .parts = { R"((block (cleanup (1 (builtin "File.close"))) (callDirect (builtin "println"))" } },
        { .source =
              "let f (path: str): result<i64, str> =\n    let use _ = (File.open path \"r\")?\n    Ok 1",
          .parts = { R"((block (cleanup (1 (builtin "File.close"))) (let 1 "")" } },
        { .source = "let f (path: str): result<i64, str> =\n    let manual a = (File.open path \"r\")?\n    "
                    "File.close "
                    "a\n    Ok 1",
          .parts = { R"((block (cleanup) (let 1 "a")" } },
        { .source = "let use a = (File.open \"a\" \"r\")?\nlet n = 1\nlet use b = (File.open \"b\" \"r\")?",
          .parts = { R"((main (notChecked) (cleanup (0 (builtin "File.close")) (2 (builtin "File.close"))))" } },
        // The last statement binds a name.
        { .source = "let f (path: str): unit =\n    match File.open path \"r\" with\n    | Ok a -> ()\n    | "
                    "Error _ "
                    "-> ()",
          .parts = { R"((block (cleanup (1 (builtin "File.close"))) (unit)))" } },
    });
    CHECK(treeOf(R"(let use a = (File.open "a" "r") ?| (File.open "b" "r")?)",
                 "M.endo",
                 endo::typedtree::FileKind::Module)
              .contains("'?'"));
}

TEST_CASE("Lowering: two names of one value close it once")
{
    checkSamples({
        { .source = "let f (path: str): i64 =\n    match File.open path \"r\" with\n    | Ok (h as k) -> 1\n"
                    "    | Error _ -> 0",
          .parts = { R"((arm (case "Ok" (as 1 "k" (bind 2 "h"))) (block (cleanup (2 (builtin "File.close"))) (int 1)))" } },
        { .source =
              "let f (path: str): i64 =\n    match File.open path \"r\" with\n    | Ok ((h as k) as l) -> 1\n"
              "    | Error _ -> 0",
          .parts = { R"((block (cleanup (3 (builtin "File.close"))) (int 1)))" } },
        // A name for something that only holds the value does not close it.
        { .source = "let f (path: str): i64 =\n    match File.open path \"r\" with\n    | (Ok h) as r -> 1\n"
                    "    | Error _ -> 0",
          .parts = { R"((block (cleanup (2 (builtin "File.close"))) (int 1)))" } },
        // The alternatives can name them in another order.
        { .source =
              "type U = | A of FileHandle | B of FileHandle\nlet g (): U = unreachable\nlet f (): i64 =\n"
              "    match g () with\n    | A (h as k) | B (k as h) -> 1",
          .parts = { R"((block (cleanup (2 (builtin "File.close"))) (int 1)))" } },
        { .source = "let g (): (FileHandle, FileHandle) = unreachable\nlet f (): i64 =\n"
                    "    match g () with\n    | (a as b, c) -> 1",
          .parts = { R"((block (cleanup (2 (builtin "File.close")) (3 (builtin "File.close"))) (int 1)))" } },
    });
}

TEST_CASE("Lowering: a name in the subject owns a handle only if its type can hold one")
{
    constexpr auto Types = std::string_view { "type Fail = { why: str }\n"
                                              "type R<'a> = { x: 'a; h: result<FileHandle, str> }\n"
                                              "type Tree = | Leaf of i64 | Node of list<Tree>\n"
                                              "type Files = | Nothing | More of FileHandle * Files\n"
                                              "type Box<'a> = { inner: option<'a> }\n"
                                              "let setup (): result<unit, Fail> = unreachable\n"
                                              "let make (): result<FileHandle, Fail> = unreachable\n"
                                              "let openIt (): result<FileHandle, str> = unreachable\n" };

    struct Row
    {
        std::string_view parameters;
        std::string_view body;
        bool isClosed;
    };

    auto const rows = std::to_array<Row>({
        { .parameters = "()",
          .body =
              "match (match setup () with | Ok () -> make () | Error e -> Error e) with | Ok h -> 1 | _ -> 0",
          .isClosed = true },
        { .parameters = "(xs: list<i64>)",
          .body = "match { x = xs; h = openIt () } with | { x = _; h = Ok h } -> 1 | _ -> 0",
          .isClosed = true },
        { .parameters = "(xs: list<i64>)",
          .body = "match Some (xs, openIt ()) with | Some (_, Ok h) -> 1 | _ -> 0",
          .isClosed = true },
        { .parameters = "(t: Tree)",
          .body = "match Some (t, openIt ()) with | Some (_, Ok h) -> 1 | _ -> 0",
          .isClosed = true },
        { .parameters = "(b: Box<list<i64>>)",
          .body = "match Some (b, openIt ()) with | Some (_, Ok h) -> 1 | _ -> 0",
          .isClosed = true },
        // A function can give one, but no pattern takes it out of the function.
        { .parameters = "(open: str -> FileHandle)",
          .body = "match { x = open; h = openIt () } with | { x = _; h = Ok h } -> 1 | _ -> 0",
          .isClosed = true },
        { .parameters = "(close: FileHandle -> unit)",
          .body = "match Some (close, openIt ()) with | Some (_, Ok h) -> 1 | _ -> 0",
          .isClosed = true },
        // Nobody knows what a call of it gives.
        { .parameters = "(open: str -> FileHandle)",
          .body = "match Some (open \"a\") with | Some h -> 1 | _ -> 0",
          .isClosed = false },
        // These can hold one, so the name may be its owner.
        { .parameters = "(b: Box<FileHandle>)",
          .body = "match Some b with | Some { inner = Some h } -> 1 | _ -> 0",
          .isClosed = false },
        { .parameters = "(fs: Files)",
          .body = "match Some fs with | Some (More (h, _)) -> 1 | _ -> 0",
          .isClosed = false },
        { .parameters = "(r: R<i64>)",
          .body = "match [r] with | [{ x = _; h = Ok h }] -> 1 | _ -> 0",
          .isClosed = false },
        // Of a value that is written there, each part is looked at on its own.
        { .parameters = "(x: 'a)",
          .body = "match Some (x, openIt ()) with | Some (_, Ok h) -> 1 | _ -> 0",
          .isClosed = true },
    });
    for (auto const& [parameters, body, isClosed]: rows)
    {
        CAPTURE(parameters, body);
        auto const shape = shapeOf(std::format("{}let f {}: i64 =\n    {}", Types, parameters, body));
        CAPTURE(shape);
        CHECK(shape.contains("(arm "));
        CHECK(shape.contains("(block (cleanup (") == isClosed);
    }
}

TEST_CASE("Lowering: what a 'ref' or 'lazy' hands out still belongs to it")
{
    struct Row
    {
        std::string_view subject;
        bool isClosed;
    };

    auto const rows = std::to_array<Row>({
        { .subject = "Some r.value", .isClosed = false },
        { .subject = "Some (force l)", .isClosed = false },
        { .subject = "Some (l |> force)", .isClosed = false },
        { .subject = "Some (force (l))", .isClosed = false },
        // Without a name for the `ref` or the like, but with one for the handle.
        { .subject = "Some (ref g).value", .isClosed = false },
        { .subject = "Some (force (lazy g))", .isClosed = false },
        { .subject = "Some (g, 1).0", .isClosed = false },
        { .subject = "Some [g][0]", .isClosed = false },
        // Nothing has a name here.
        { .subject = "Some (ref (make ())).value", .isClosed = true },
        { .subject = "Some (force (lazy (make ())))", .isClosed = true },
        { .subject = "Some (make (), 1).0", .isClosed = true },
    });
    for (auto const& [subject, isClosed]: rows)
    {
        CAPTURE(subject);
        auto const shape =
            shapeOf(std::format("let make (): FileHandle = unreachable\n"
                                "let f (r: ref<FileHandle>) (l: lazy<FileHandle>) (g: FileHandle): i64 =\n"
                                "    match {} with\n    | Some h -> 1\n    | None -> 0",
                                subject));
        CAPTURE(shape);
        CHECK(shape.contains("(arm "));
        CHECK(shape.contains("(block (cleanup (") == isClosed);
    }
}

TEST_CASE("Lowering: a call can give back the handle that it was given")
{
    struct Row
    {
        std::string_view subject;
        bool isClosed;
    };

    auto const rows = std::to_array<Row>({
        // What is given has a name, so what comes back may be the same.
        { .subject = "(Some) g", .isClosed = false },
        { .subject = "g |> (Some)", .isClosed = false },
        { .subject = "g |> (Some _)", .isClosed = false },
        { .subject = "(fun x -> Some x) g", .isClosed = false },
        { .subject = "l |> (force >> Some)", .isClosed = false },
        { .subject = "l |> force |> Some", .isClosed = false },
        { .subject = "Some ((force) l)", .isClosed = false },
        { .subject = "Some (fst (g, 1))", .isClosed = false },
        { .subject = "Some (own (g, 1))", .isClosed = false },
        { .subject = "Some (again g)", .isClosed = false },
        { .subject = "Some (Option.defaultValue g None)", .isClosed = false },
        { .subject = "(append [Some (make ())] all)[0]", .isClosed = false },
        { .subject = "([Some (make ())] |> append all)[0]", .isClosed = false },
        { .subject = "(all.append [])[0]", .isClosed = false },
        { .subject = "[g].head", .isClosed = false },
        // So is what a comprehension runs over, or puts into its elements.
        { .subject = "Some [for h in [g] -> h][0]", .isClosed = false },
        { .subject = "[for o in all -> o][0]", .isClosed = false },
        { .subject = "Some [for i in 1..2 -> g][0]", .isClosed = false },
        // Nothing that is given can hold a handle.
        { .subject = "Some (make ())", .isClosed = true },
        { .subject = "openIn \"dir\"", .isClosed = true },
        { .subject = "openIn path", .isClosed = true },
        { .subject = "path |> openIn", .isClosed = true },
        { .subject = "(File.open path \"r\") |> toOption", .isClosed = true },
        { .subject = "openIn (nameOf g)", .isClosed = true },
        { .subject = "make () |> (Some _)", .isClosed = true },
        { .subject = "(fun x -> Some x) (make ())", .isClosed = true },
        // The other elements are lost, so nobody is sure.
        { .subject = "[for p in [path] -> openIn p][0]", .isClosed = false },
        { .subject = "Some [for h in [make ()] -> h][0]", .isClosed = false },
    });
    for (auto const& [subject, isClosed]: rows)
    {
        CAPTURE(subject);
        auto const shape = shapeOf(std::format(
            "let make (): FileHandle = unreachable\n"
            "let openIn (dir: str): option<FileHandle> = unreachable\n"
            "let toOption (r: result<FileHandle, str>): option<FileHandle> = unreachable\n"
            "let nameOf (h: FileHandle): str = unreachable\n"
            "let again (h: FileHandle): FileHandle = h\n"
            "let own (p: (FileHandle, i64)) = p.0\n"
            "let f (path: str) (l: lazy<FileHandle>) (g: FileHandle) (all: list<option<FileHandle>>): i64 =\n"
            "    match {} with\n    | Some h -> 1\n    | None -> 0",
            subject));
        CAPTURE(shape);
        CHECK(shape.contains("(arm "));
        CHECK(shape.contains("(block (cleanup (") == isClosed);
    }
}

TEST_CASE("Lowering: an arm that gives its handle on does not close it")
{
    constexpr auto Functions = std::string_view { "type H = { h: FileHandle; n: i64 }\n"
                                                  "let make (n: str): result<FileHandle, str> = unreachable\n"
                                                  "let use2 (h: FileHandle): i64 = unreachable\n" };

    struct Row
    {
        std::string_view body;
        std::string_view cleanup; ///< The only `cleanup` with something in it; empty if there is none.
    };

    auto const rows = std::to_array<Row>({
        { .body = R"x(match make "a" with | Ok f -> Ok f | Error e -> Error e)x", .cleanup = "" },
        { .body = R"x(match make "a" with | Ok (f as g) -> Some g | Error _ -> None)x", .cleanup = "" },
        { .body = R"x(match make "a" with | (Ok f) as r -> r | r -> r)x", .cleanup = "" },
        { .body = R"x(match make "a" with | Ok f -> [(f, 1)] | Error _ -> [])x", .cleanup = "" },
        { .body = R"x(match make "a" with | Ok f -> Some { h = f; n = 1 } | Error _ -> None)x",
          .cleanup = "" },
        { .body = R"x(match make "a" with | Ok f -> f |> Some | Error _ -> None)x", .cleanup = "" },
        // Only the other one is closed.
        { .body = R"x(match (make "a", make "b") with | (Ok f, Ok g) -> Some f | _ -> None)x",
          .cleanup = R"x((cleanup (2 (builtin "File.close"))))x" },
        // What is given on is still new, so the next arm closes it.
        { .body = "match (match make \"a\" with | Ok f -> Some f | Error _ -> None) with\n    | Some g -> "
                  "use2 g\n"
                  "    | None -> 0",
          .cleanup = R"x((cleanup (2 (builtin "File.close"))))x" },
    });
    for (auto const& [body, cleanup]: rows)
    {
        CAPTURE(body);
        auto const shape = shapeOf(std::format("{}let f () =\n    {}", Functions, body));
        CAPTURE(shape);
        CHECK(shape.contains("(arm "));
        CHECK(shape.contains("(block (cleanup (") != cleanup.empty());
        CHECK(shape.contains(cleanup));
    }
}

TEST_CASE("Lowering: an arm gives a handle on in every path, or closes it itself")
{
    constexpr auto Functions = std::string_view { "type H = { h: FileHandle; n: i64 }\n"
                                                  "let make (n: str): result<FileHandle, str> = unreachable\n"
                                                  "let record (): H = unreachable\n"
                                                  "let nameOf (h: FileHandle): str = unreachable\n" };
    auto const bodies = std::to_array<std::string_view>({
        "match make \"a\" with\n    | Ok f ->\n        println 1\n        Ok f\n    | Error e -> Error e",
        "match make \"a\" with | Ok f -> Some (f, n + 1) | Error _ -> None",
        "match make \"a\" with | Ok f -> Some (f, nameOf f) | Error _ -> None",
        R"-(match make "a" with | Ok f -> Some (f, $"file {n}") | Error _ -> None)-",
        "match make \"a\" with | Ok f -> f :: [] | Error _ -> []",
        "match make \"a\" with | Ok f -> (if n > 1 then Some (f, 1) else Some (f, 2)) | Error _ -> None",
        "match make \"a\" with | Ok f -> (match n with | 1 -> Ok f | 2 -> unreachable | _ -> f |> Ok) | r -> "
        "r",
        "match make \"a\" with | Ok f -> (let m = n + 1 in Some (f, m)) | Error _ -> None",
        "match make \"a\" with\n    | (Ok (f as g)) as r ->\n        println 1\n        (r, 1)\n    | r -> "
        "(r, 1)",
        // A part of what `as` names.
        "match (make \"a\", 1) with | (Ok f, _) as r -> r.0 | (r, _) -> r",
        "match record () with | { h = f; n = _ } as r -> r.h",
        // The program closes it where it does not give it on.
        "match make \"a\" with\n    | Ok f ->\n        if n > 1 then\n            Some f\n        else\n"
        "            File.close f\n            None\n    | Error _ -> None",
        // What the hint for '?' says.
        "match make \"a\" with\n    | Ok f ->\n        match File.readLine f with\n        | Ok line -> Ok "
        "(f, line)\n"
        "        | Error e ->\n            File.close f\n            Error e\n    | Error e -> Error e",
        "match make \"a\" with\n    | Ok f ->\n        if n > 1 then\n            File.close f\n            "
        "exit 1\n"
        "        Ok f\n    | r -> r",
        // What it gives on can be used later too.
        "match make \"a\" with | Ok f -> Some (f, fun () -> nameOf f) | Error _ -> None",
    });
    for (auto const body: bodies)
    {
        CAPTURE(body);
        auto const text = treeOf(std::format("{}let f (n: i64) =\n    {}", Functions, body));
        CAPTURE(text);
        CHECK(text.starts_with("(tree"));
        CHECK_FALSE(text.contains("(cleanup ("));
    }
}

TEST_CASE("Lowering: an arm cannot give out what it closes")
{
    constexpr auto Functions = std::string_view { "let make (n: str): result<FileHandle, str> = unreachable\n"
                                                  "let use2 (h: FileHandle): i64 = unreachable\n"
                                                  "let show (h: FileHandle) (n: i64) = n\n" };
    constexpr auto OtherPath =
        std::string_view { "write 'File.close f' in each path that does not give it out" };
    constexpr auto Leaves = std::string_view {
        "take apart with 'match' what can leave with '?', and write 'File.close f' where it is not given out"
    };
    constexpr auto Part = std::string_view { "give on 'f' itself, which the pattern names" };
    constexpr auto Later = std::string_view { "read what is needed into a list first, or give 'f' out too" };

    struct Row
    {
        std::string_view body;
        std::string_view place; ///< Empty if it is right.
        std::string_view hint;
        std::string_view what = "is closed at the end of this arm";
    };

    constexpr auto Runs = std::string_view { "is closed at the end of this arm, and this runs later" };
    auto const rows = std::to_array<Row>({
        { .body =
              "match make \"a\" with\n    | Ok f -> if 1 > 2 then Some f else None\n    | Error e -> None",
          .place = "6:34",
          .hint = OtherPath },
        { .body = "match make \"a\" with\n    | Ok f ->\n        let n = (Some 1)?\n        Some (f, n)\n    "
                  "| Error e -> None",
          .place = "8:15",
          .hint = Leaves },
        { .body = "match make \"a\" with\n    | Ok f ->\n        if 1 > 2 then exit 1\n        Some f\n    | "
                  "Error e -> None",
          .place = "8:14",
          .hint = Leaves },
        // It gives only one of both on.
        { .body = "match (make \"a\", make \"b\") with\n    | (Ok f, Ok g) as r -> Some r.0\n    | _ -> None",
          .place = "6:33",
          .hint = Part },
        { .body = "match [use2; use2] with\n    | [f; g] as l -> Some l[0]\n    | _ -> None",
          .place = "",
          .hint = "" },
        // What runs later.
        { .body = "match make \"a\" with\n    | Ok f -> Some (fun () -> use2 f)\n    | Error e -> None",
          .place = "6:36",
          .hint = Later,
          .what = Runs },
        { .body = "match make \"a\" with\n    | Ok f -> Some (seq { yield (use2 f) })\n    | Error e -> None",
          .place = "6:39",
          .hint = Later,
          .what = Runs },
        { .body = "match make \"a\" with\n    | Ok f -> Some (lazy (use2 f))\n    | Error e -> None",
          .place = "6:32",
          .hint = Later,
          .what = Runs },
        { .body = "match make \"a\" with\n    | Ok f -> Some (show f)\n    | Error e -> None",
          .place = "6:26",
          .hint = Later,
          .what = Runs },
        { .body = "match make \"a\" with\n    | Ok f -> Some (use2 f)\n    | Error e -> None",
          .place = "",
          .hint = "" },
        { .body =
              "match make \"a\" with\n    | Ok f ->\n        println 1\n        use2 f\n    | Error e -> 0",
          .place = "",
          .hint = "" },
        { .body = "match make \"a\" with\n    | Ok f -> map (fun n -> show f n) [1]\n    | Error e -> []",
          .place = "",
          .hint = "" },
    });
    for (auto const& [body, place, hint, what]: rows)
    {
        CAPTURE(body);
        auto const text = treeOf(std::format("{}let f () =\n    {}", Functions, body));
        CAPTURE(text);
        if (place.empty())
            CHECK(text.starts_with("(tree"));
        else
            CHECK(text == std::format("{} 'f' {} -> {}\n", place, what, hint));
    }
    // A generic function reports it once. Whoever calls it gets a new value, as from one at the top level.
    auto const text = treeOf(std::format("{}let f () =\n    let g x =\n        match make \"a\" with\n"
                                         "        | Ok f -> if 1 > 2 then Some (f, x) else None\n"
                                         "        | _ -> None\n    ((g 1).isSome, (g \"a\").isSome)",
                                         Functions));
    CAPTURE(text);
    CHECK(text.starts_with("7:39 'f' is closed at the end of this arm"));
    CHECK(text.contains("\n9:6 nothing closes this value"));
    CHECK(text.contains("\n9:20 nothing closes this value"));
    CHECK(std::ranges::count(text, '\n') == 3);
}

TEST_CASE("Lowering: the alternatives of an arm agree on who closes a value")
{
    constexpr auto Types = std::string_view { "type S = { o: option<FileHandle> }\n"
                                              "let openIt (): result<FileHandle, str> = unreachable\n"
                                              "let f (o: option<FileHandle>) (s: S): i64 =\n    " };
    auto const treeOfBody = [&](std::string_view body) {
        return treeOf(std::format("{}{}", Types, body));
    };
    CHECK(treeOfBody("match (o, openIt ()) with\n    | (Some h, Error _) | (None, Ok h) -> 1\n    | _ -> 0")
          == "5:7 one alternative takes 'h' from 'o', which keeps it, and another one takes a new value that "
             "is "
             "closed here -> write an arm for each of them\n");
    // In the other order, and with a part of a name.
    CHECK(treeOfBody("match (openIt (), s.o) with\n    | (Ok h, None) | (Error _, Some h) -> 1\n    | _ -> 0")
          == "5:7 one alternative takes 'h' from 's', which keeps it, and another one takes a new value that "
             "is "
             "closed here -> write an arm for each of them\n");
    // Deeper inside, with a second name.
    CHECK(
        treeOfBody(
            "match ((o, openIt ()), 1) with\n    | (((Some (h as k), Error _) | (None, Ok (h as k))), _) -> "
            "1\n    | _ -> 0")
            .contains("one alternative takes 'h' from 'o'"));
    // The value of a module is named without the module.
    CHECK(treeOf("let openIt (): result<FileHandle, str> = unreachable\n"
                 "module M =\n    let own: option<FileHandle> = None\n"
                 "let n =\n    match (M.own, openIt ()) with\n    | (Some h, Error _) | (None, Ok h) -> 1\n  "
                 "  | _ -> 0")
              .contains("one alternative takes 'h' from 'M.own'"));
    // A generic function reports it once. Whoever calls it gets a new value, as from one at the top level.
    CHECK(treeOf(std::format(
              "{}let g x =\n        match (o, openIt ()) with\n        | (Some h, Error _) | (None, "
              "Ok h) -> x\n        | _ -> x\n    ignore (g \"a\")\n    g 1",
              Types))
          == "6:11 one alternative takes 'h' from 'o', which keeps it, and another one takes a new value "
             "that is "
             "closed here -> write an arm for each of them\n");
    // All are kept, or all are new.
    CHECK(treeOfBody("match (o, s.o) with\n    | (Some h, None) | (None, Some h) -> 1\n    | _ -> 0")
              .contains("(or "));
    CHECK(treeOfBody(
              "match (openIt (), openIt ()) with\n    | (Ok h, Error _) | (Error _, Ok h) -> 1\n    | _ -> 0")
              .contains("(cleanup ("));
    CHECK(
        treeOfBody(
            "match (o, openIt ()) with\n    | (Some h, Error _) -> 1\n    | (None, Ok h) -> 1\n    | _ -> 0")
            .contains("(cleanup ("));
}

TEST_CASE("Lowering: an arm closes only what is new")
{
    constexpr auto Closed = std::string_view { R"((block (cleanup ()" };
    constexpr auto Types = std::string_view { "type S = { h: option<FileHandle> }\n"
                                              "let make (): option<FileHandle> = unreachable\n"
                                              "let P with\n    get (): option<FileHandle> = make ()\n"
                                              "let k (c: bool) (path: str) (s: S) (o: option<FileHandle>) "
                                              "(all: list<option<FileHandle>>) (g: FileHandle): " };

    struct Row
    {
        std::string_view body;
        std::string_view result;
        bool isClosed;
    };

    auto const rows = std::to_array<Row>({
        // What a name has, or a part of it, belongs to that name.
        { .body = "match o with | Some h -> 1 | None -> 0", .result = "i64", .isClosed = false },
        { .body = "match (o) with | Some h -> 1 | None -> 0", .result = "i64", .isClosed = false },
        { .body = "match s.h with | Some h -> 1 | None -> 0", .result = "i64", .isClosed = false },
        { .body = "match s with | { h = Some h } -> 1 | _ -> 0", .result = "i64", .isClosed = false },
        { .body = "match all[0] with | Some h -> 1 | None -> 0", .result = "i64", .isClosed = false },
        { .body = "match all with | (Some h) :: _ -> 1 | _ -> 0", .result = "i64", .isClosed = false },
        { .body = "match o? with | h -> Some 1", .result = "option<i64>", .isClosed = false },
        { .body = "match g with | h -> 1", .result = "i64", .isClosed = false },
        // Also if it is put into something new.
        { .body = "match (g, 1) with | (h, n) -> n", .result = "i64", .isClosed = false },
        { .body = "match ((o, 1), 2) with | ((Some h, _), n) -> n | _ -> 0",
          .result = "i64",
          .isClosed = false },
        { .body = "match Some g with | Some h -> 1 | None -> 0", .result = "i64", .isClosed = false },
        { .body = "match (g |> Some) with | Some h -> 1 | None -> 0", .result = "i64", .isClosed = false },
        { .body = "match [g] with | [h] -> 1 | _ -> 0", .result = "i64", .isClosed = false },
        { .body = "match (if c then o else make ()) with | Some h -> 1 | None -> 0",
          .result = "i64",
          .isClosed = false },
        // The result of a call or of a property is new.
        { .body = "match make () with | Some h -> 1 | None -> 0", .result = "i64", .isClosed = true },
        { .body = "match (make ()) with | Some h -> 1 | None -> 0", .result = "i64", .isClosed = true },
        { .body = "match P with | Some h -> 1 | None -> 0", .result = "i64", .isClosed = true },
        { .body = "match (make ())? with | h -> Some 1", .result = "option<i64>", .isClosed = true },
        { .body = "match (if c then make () else None) with | Some h -> 1 | None -> 0",
          .result = "i64",
          .isClosed = true },
        { .body = "match [(make (), path)] with | [(Some h, _)] -> 1 | _ -> 0",
          .result = "i64",
          .isClosed = true },
        { .body = "match (path, make ()) with | (_, Some h) -> 1 | _ -> 0",
          .result = "i64",
          .isClosed = true },
    });
    for (auto const& [body, result, isClosed]: rows)
    {
        CAPTURE(body);
        auto const shape = shapeOf(std::format("{}{} =\n    {}", Types, result, body));
        CAPTURE(shape);
        CHECK(shape.contains("(arm "));
        CHECK(shape.contains(Closed) == isClosed);
    }

    checkSamples({
        // Each part of a tuple has its own owner.
        { .source = "let f (path: str): result<i64, str> =\n"
                    "    let use h = (File.open path \"r\")?\n"
                    "    match (h, File.open path \"r\") with\n"
                    "    | (g, Ok n) -> Ok 1\n"
                    "    | _ -> Ok 2",
          .parts = { R"((arm (tuple (bind 4 "g") (case "Ok" (bind 5 "n"))) (block (cleanup (5 (builtin "File.close"))))" } },
    });
}

TEST_CASE("Lowering: a loop over new values closes each of them")
{
    auto const shape = shapeOf("let openAll (): list<FileHandle> = unreachable\n"
                               "let f (hs: list<FileHandle>): unit =\n"
                               "    for h in openAll () do println (File.readLine h)\n"
                               "    for h in hs do println (File.readLine h)\n");
    CAPTURE(shape);
    auto const first = shape.find("(cleanup (2 (builtin \"File.close\")))");
    REQUIRE(first != std::string::npos);
    CHECK(shape.find("(builtin \"File.close\")", first + 30) == std::string::npos);
}
