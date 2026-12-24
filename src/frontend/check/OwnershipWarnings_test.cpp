// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <format>
#include <string>
#include <string_view>
#include <tuple>

#include <frontend/check/Library.hpp>
#include <frontend/check/Rules.hpp>
#include <frontend/check/TestInference.hpp>
#include <frontend/check/TestLowering.hpp>

/// Warnings about values that nothing closes.
using namespace endo::frontend;
using namespace endo::frontend::testing;

namespace
{

/// The body of a function, and the start of what is reported for it.
struct Row
{
    std::string_view body;
    std::string_view expected; ///< Empty if nothing is reported.
};

constexpr auto Functions = std::string_view {
    "let make (n: str): result<FileHandle, str> = unreachable\n"
    "let one (n: str): FileHandle = unreachable\n"
    "let logged (log: FileHandle) (n: str): result<FileHandle, str> = unreachable\n"
    "let look (h: FileHandle): i64 = unreachable\n"
    "let same x = x\n"
    "let f (g: FileHandle) (o: option<FileHandle>) (p: str) (x: 'a) (c: bool) (all: list<FileHandle>) =\n    "
};

/// Checks what is reported for each body.
template <std::size_t N>
void checkRows(std::array<Row, N> const& rows)
{
    for (auto const& [body, expected]: rows)
    {
        CAPTURE(body);
        auto const result = lowered(std::format("{}{}", Functions, body));
        auto const text = messages(result.diagnostics);
        CAPTURE(text);
        CHECK(result.tree.has_value()); // A warning does not keep a program from running.
        CHECK(text.starts_with(expected));
        CHECK(std::ranges::count(text, '\n') == (expected.empty() ? 0 : 1));
        for (auto const& diagnostic: result.diagnostics)
            CHECK(diagnostic.severity == Severity::Warning);
    }
}

} // namespace

TEST_CASE("Ownership: an arm names a value that may be new, and does not close it")
{
    checkRows(std::to_array<Row>({
        { .body = "match logged g p with\n    | Ok h -> look h\n    | _ -> 0",
          .expected =
              "8:10 nothing closes 'h' if it is a new value -> bind it with 'let use', or open it in a "
              "'match' of its own" },
        { .body = "match Some (o, make p) with\n    | Some (_, Ok h) -> look h\n    | _ -> 0",
          .expected = "8:19 nothing closes 'h'" },
        { .body = "match Some (x, make p) with\n    | Some (_, Ok h) -> look h\n    | _ -> 0",
          .expected = "8:19 nothing closes 'h'" },
        { .body = "match [g; one p] with\n    | [_; h] -> look h\n    | _ -> 0",
          .expected = "8:11 nothing closes 'h'" },
        { .body = "match (if c then o else Some (one p)) with\n    | Some h -> look h\n    | _ -> 0",
          .expected = "8:12 nothing closes 'h'" },
        { .body = "match logged g p with\n    | Ok _ -> 1\n    | _ -> 0",
          .expected = "8:10 nothing closes this value if it is a new one -> bind it with 'let use'" },
        { .body = "match (match make p with | Ok h -> h | Error _ -> g) with\n    | k -> look k",
          .expected = "8:7 nothing closes 'k' if it is a new value" },
        // All that is in the subject belongs to a name.
        { .body = "match o with\n    | Some h -> look h\n    | _ -> 0", .expected = "" },
        { .body = "match Some (o, 1) with\n    | Some (Some h, _) -> look h\n    | _ -> 0", .expected = "" },
        { .body = "match (if c then o else Some g) with\n    | Some h -> look h\n    | _ -> 0",
          .expected = "" },
        // These functions only give back what they are given.
        { .body = "match Some (fst (g, 1)) with\n    | Some h -> look h\n    | _ -> 0", .expected = "" },
        { .body = "match all.head with\n    | Some h -> look h\n    | _ -> 0", .expected = "" },
        { .body = "match same o with\n    | Some h -> look h\n    | _ -> 0", .expected = "" },
        { .body = "match Option.defaultValue g o |> Some with\n    | Some h -> look h\n    | _ -> 0",
          .expected = "" },
        { .body = "match map Some all with\n    | [Some h] -> look h\n    | _ -> 0", .expected = "" },
        // The arm closes it, the program does, or it is given on.
        { .body = "match make p with\n    | Ok h -> look h\n    | _ -> 0", .expected = "" },
        { .body = "match (g, make p) with\n    | (k, Ok h) -> look h\n    | _ -> 0", .expected = "" },
        { .body = "match logged g p with\n    | Ok h -> File.close h\n    | _ -> ()", .expected = "" },
        { .body = "match logged g p with\n    | Ok h ->\n        println (look h)\n        h |> File.close\n "
                  "   | _ -> ()",
          .expected = "" },
        { .body = "match logged g p with\n    | Ok h -> Some h\n    | _ -> None", .expected = "" },
        { .body = "match logged g p with\n    | Ok h ->\n        println 1\n        Some h\n    | _ -> None",
          .expected = "" },
    }));
}

TEST_CASE("Ownership: no name takes a new value")
{
    checkRows(std::to_array<Row>({
        { .body = "match make p with\n    | Ok _ -> 1\n    | Error _ -> 0",
          .expected = "8:10 nothing closes this value -> give it a name: an arm closes what it names" },
        { .body = "match (make p, 1) with\n    | (Error _, _) -> 1\n    | (Ok _, n) -> n",
          .expected = "9:11 nothing closes this value" },
        { .body = "match make p with\n    | _ -> 1",
          .expected = "8:7 nothing closes this value -> take it apart: an arm closes what it names" },
        { .body = "match make p with\n    | r -> if r.isOk then 1 else 0",
          .expected = "8:7 'r' holds a value that nothing closes -> take it apart here: an arm closes what "
                      "it names" },
        { .body = "ignore (make p)",
          .expected = "7:12 nothing closes this value -> take it apart with 'match'" },
        { .body = "make p |> ignore", .expected = "7:5 nothing closes this value" },
        { .body = "ignore (one p)", .expected = "7:12 nothing closes this value -> bind it with 'let use'" },
        { .body = "File.readLine (one p)",
          .expected = "7:19 nothing closes this value -> bind it with 'let use'" },
        { .body = "look (one p)",
          .expected = "7:10 nothing closes this value unless the function does -> bind it with 'let use'" },
        { .body = "(make p).isOk",
          .expected = "7:5 nothing closes this value -> take it apart with 'match'" },
        // An arm gave it on.
        { .body = "(match make p with | Ok h -> Some h | Error _ -> None).isSome",
          .expected = "7:5 nothing closes this value" },
        { .body = "look (match make p with | Ok h -> h | Error _ -> unreachable)",
          .expected = "7:10 nothing closes this value unless the function does" },
        { .body = "match (match make p with | Ok h -> Some h | Error _ -> None) with\n    | Some _ -> 1\n    "
                  "| None -> 0",
          .expected = "8:12 nothing closes this value" },
        { .body = "match (match make p with | Ok h -> Some h | Error _ -> None) with\n    | r -> if r.isSome "
                  "then 1 else 0",
          .expected = "8:7 'r' holds a value that nothing closes" },
        // What is left for the last arm has no handle in it.
        { .body = "match make p with\n    | Ok h -> look h\n    | _ -> 0", .expected = "" },
        { .body = "match make p with\n    | Ok h -> look h\n    | r -> if r.isOk then 1 else 0",
          .expected = "" },
        { .body = "match make p with\n    | r -> r", .expected = "" },
        { .body = "match make p with\n    | (Ok h) as r -> look h\n    | _ -> 0", .expected = "" },
        // It belongs to a name.
        { .body = "match o with\n    | Some _ -> 1\n    | None -> 0", .expected = "" },
        { .body = "ignore g", .expected = "" },
        { .body = "look g", .expected = "" },
        { .body = "o.isSome", .expected = "" },
        // Something closes it, or takes it on.
        { .body = "File.close (one p)", .expected = "" },
        { .body = "[one p] |> map File.close", .expected = "" },
        { .body = "same (one p)", .expected = "" },
        { .body = "Ok (one p, 1)", .expected = "" },
        { .body = "let use h = one p\n    look h", .expected = "" },
        // The arms of a 'try' take only what went wrong.
        { .body = "try look ((make p)?) with\n    | _ -> 0",
          .expected = "7:14 nothing closes this value unless" },
        { .body = "ignore (look g)", .expected = "" },
    }));
}

TEST_CASE("Ownership: an arm that gives a value on can use it before that")
{
    // While the arm runs, the value belongs to its name: nothing in the arm closes it, and nothing is
    // reported.
    for (auto const body: std::to_array<std::string_view>({
             "match Some h with\n        | Some y -> println (look y)\n        | None -> ()\n        Ok h",
             "match (h, 1) with\n        | (y, 1) -> println (look y)\n        | (y, _) -> ()\n        Ok h",
             "match h with\n        | y -> println (look y)\n        Ok h",
             "match Some h with\n        | Some _ -> ()\n        | None -> ()\n        Ok h",
             "println (look h)\n        Ok h",
             "let first = File.readLine h\n        println first.isOk\n        Ok h",
             "ignore (Some h)\n        Ok h",
         }))
    {
        CAPTURE(body);
        auto const source = std::format(
            "{}match make p with\n    | Ok h ->\n        {}\n    | Error e -> Error e", Functions, body);
        auto const result = lowered(source);
        auto const text = messages(result.diagnostics);
        CAPTURE(text);
        CHECK(text.empty());
        CHECK_FALSE(treeOf(source).contains("(cleanup ("));
    }
    auto const source =
        std::format("{}match make p with\n    | (Ok h) as r ->\n        match r with\n        | Ok y -> "
                    "println (look y)\n        | _ -> ()\n        r\n    | r -> r",
                    Functions);
    CHECK(lowered(source).diagnostics.empty());
    CHECK_FALSE(treeOf(source).contains("(cleanup ("));
}

TEST_CASE("Ownership: the copies of a generic function report once")
{
    auto const result = lowered(
        "let make (n: str): result<FileHandle, str> = unreachable\nlet f () =\n    let g x =\n        match "
        "make \"a\" with\n        | Ok _ -> Some x\n        | _ -> None\n    ((g 1).isSome, (g "
        "\"a\").isSome)");
    auto const text = messages(result.diagnostics);
    CAPTURE(text);
    CHECK(text.starts_with("5:14 nothing closes this value"));
    CHECK(std::ranges::count(text, '\n') == 1);
}

TEST_CASE("Ownership: nothing is reported for the library")
{
    auto const& library = builtInLibrary();
    for (auto const& [name, file]: library.files)
    {
        auto diagnostics = Diagnostics { name };
        std::ignore = checkRules(file, library.catalogue, {}, diagnostics);
        CHECK(diagnostics.all().empty());
    }
    CHECK(lowerLibrary(library).has_value());
}
