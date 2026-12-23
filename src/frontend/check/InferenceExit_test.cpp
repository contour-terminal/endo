// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <array>
#include <format>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <frontend/check/TestInference.hpp>

using namespace endo::frontend;
using namespace endo::frontend::testing;
using Catch::Generators::from_range;
using Catch::Matchers::ContainsSubstring;

namespace
{

/// Declarations that the samples use.
constexpr auto Types = std::string_view { "type Port = i64 where self >= 1\n"
                                          "type User = { name: str; boss: option<User> }\n" };

/// A source behind the declarations, and the type of its last definition or a part of the message.
struct Sample
{
    std::string_view source;
    std::string_view expected;
};

constexpr auto TypeSamples = std::to_array<Sample>({
    // A lambda in a 'try' is left on its own.
    { .source =
          "let f (a: option<i64>) = (try (let g = fun (n: i64) -> Some (n + a?) in g 1) with | None -> 0)",
      .expected = "option<i64> -> i64" },
    { .source = "let f (x: option<'a>) = (try x with | None -> unreachable)",
      .expected = "option<'a> -> 'a" },
    { .source = "let q (s: str) = (let n = (parseI64 s)? in Ok (n + 1))",
      .expected = "str -> result<i64, str>" },
    { .source = "let f (x: option<i64>) = Some (x? + 1)", .expected = "option<i64> -> option<i64>" },
    { .source = "let f x: option<i64> = Some (x? + 1)", .expected = "option<i64> -> option<i64>" },
    { .source = "let f (x: option<option<i64>>) = x?", .expected = "option<option<i64>> -> option<i64>" },
    { .source = "let f (x: result<i64, str>) (y: result<str, str>) =\n    let a = x?\n    let b = y?\n    Ok "
                "(a, b)",
      .expected = "result<i64, str> -> result<str, str> -> result<(i64, str), str>" },
    { .source = "let f (xs: list<result<i64, str>>) =\n    let mut sum = 0\n    for x in xs do\n        sum "
                "<- sum + x?\n    Ok sum",
      .expected = "list<result<i64, str>> -> result<i64, str>" },
    { .source = "let f (x: option<i64>) = map (fun n -> Some (n + x?)) [1]",
      .expected = "option<i64> -> list<option<i64>>" },
    { .source = "let f (x: result<i64, 'e>) = Ok (x?)", .expected = "result<i64, 'a> -> result<i64, 'a>" },
    { .source = "let x = (Some 1)?", .expected = "i64" },
    { .source = "let x = (parseI64 \"1\")? + 1", .expected = "i64" },
    { .source = "let safe (r: result<i64, str>) = try r with | Error _ -> 0",
      .expected = "result<i64, str> -> i64" },
    { .source = "let f (x: option<str>) = try x with | None -> \"none\"", .expected = "option<str> -> str" },
    { .source = "let f (r: result<i64, str>) = try r with | Error e -> if e == \"\" then 1 else 2",
      .expected = "result<i64, str> -> i64" },
    { .source = "let f (x: option<i64>) = (try x? + 1 with | None -> 0)", .expected = "option<i64> -> i64" },
    { .source = "let f (x: result<str, i64>) (y: result<bool, i64>) =\n    try\n        let a = x?\n        "
                "let b = y?\n        a\n    with\n    | Error code -> toText (code + 1)",
      .expected = "result<str, i64> -> result<bool, i64> -> str" },
    { .source = "let f (x: result<str, i64>) (y: result<bool, i64>) =\n    try\n        let a = x?\n        "
                "y\n    with\n    | Error code -> code > 1",
      .expected = "result<str, i64> -> result<bool, i64> -> bool" },
    { .source =
          "let f (x: option<i64>) (y: option<i64>) =\n    let n = (try x with | None -> y?)\n    Some n",
      .expected = "option<i64> -> option<i64> -> option<i64>" },
    { .source = "let f (x: i64) = (try x + 1 finally println \"done\")", .expected = "i64 -> i64" },
    { .source = "let f (x: option<i64>) = Some (try x? finally println \"done\")",
      .expected = "option<i64> -> option<i64>" },
    { .source = "let f (x: option<i64>) = x ?| 0", .expected = "option<i64> -> i64" },
    { .source = "let f (x: result<i64, str>) = x ?| 0", .expected = "result<i64, str> -> i64" },
    { .source = "let x = None ?| (Some 5 ?| 0)", .expected = "i64" },
    { .source = "let f (p: option<Port>) = p ?| 80", .expected = "option<Port> -> i64" },
    { .source = "let f (x: option<Error>) = x?.code", .expected = "option<Error> -> option<i64>" },
    { .source = "let f (x: option<User>) = x?.boss", .expected = "option<User> -> option<User>" },
    { .source = "let f (x: option<User>) = x?.boss?.name ?| \"none\"", .expected = "option<User> -> str" },
    { .source = "let f (x: option<list<str>>) = x?.length", .expected = "option<list<str>> -> option<i64>" },
});

constexpr auto ErrorSamples = std::to_array<Sample>({
    // A '_' makes a function too.
    { .source =
          "let f (o: option<i64>): option<i64> =\n    let g: option<i64> -> i64 = (_? + 1)\n    Some (g o)",
      .expected = "'?' passes None on, but the function gives i64" },
    // The end of a function with a '?'
    { .source = "let f (r: result<i64, str>) =\n    let n = r?\n    println n",
      .expected = "5:5 expected result<'a, str>, got unit -> write Ok () behind it" },
    { .source = "let f (x: option<i64>) =\n    println (x?)",
      .expected = "got unit -> write Some () behind it" },
    { .source = "let f (r: result<i64, str>) = [r?]", .expected = "got list<i64> -> end with Ok (…)" },
    { .source = "let f (r: result<i64, str>) =\n    let n = r?\n    n + 1",
      .expected = "got i64 -> end with Ok (…)" },
    { .source = "let f (r: result<i64, str>): i64 =\n    if true then 1 else \"a\"",
      .expected = "expected i64, got str" },
    { .source = "let f () =\n    & git status\n    println \"a\"",
      .expected = "got unit -> write Ok () behind it" },
    // It is wrapped already, only not in the right type.
    { .source =
          "type E = { a: i64 }\nlet f (r: result<i64, str>) (e: result<i64, E>) =\n    let n = r?\n    e",
      .expected = "expected result<'a, str>, got result<i64, E>\n" },
    // One mistake, one error
    { .source = "let f (o: option<i64>) (r: result<i64, str>) = Ok (o? + r?)",
      .expected = "'?' passes an error of the type str on, but the function gives option<" },
    { .source = "let f (r: result<i64, str>) =\n    let a = r?\n    if a > 1 then None else Some a",
      .expected = "expected result<'a, str>, got option<" },
    // Values that must be closed
    { .source = "let f h =\n    let use a = h\n    File.readLine a",
      .expected = "the type of this is not known -> add a type annotation, as in (h: FileHandle)" },
    { .source = "type FileHandle = { n: i64 }\nlet f (h: FileHandle) =\n    let use a = h\n    1",
      .expected = "'let use' is for a value that must be closed, and this is FileHandle" },
    { .source = "let f (a: option<i64>) = [try a? with | None -> \"x\"]",
      .expected = "the branches have different types: i64 and str" },
    { .source = "let f (x: option<'a>): 'a = x?", .expected = "but the function gives 'a" },
    { .source = "let f (r: result<i64, str>): u8 = try r with | Error _ -> 0",
      .expected = "expected u8, got i64" },
    { .source = "let f x = x?", .expected = "write Ok or Some" },
    { .source = "let f (x: option<i64>) = x?", .expected = "write Ok or Some" },
    { .source = "let f (x: option<i64>): i64 = x?",
      .expected = "'?' passes None on, but the function gives i64" },
    { .source = "let f (x: option<i64>): result<i64, str> = Ok (x?)",
      .expected = "'?' passes None on, but the function gives result<i64, str>" },
    { .source = "let f (x: result<i64, str>): result<i64, i64> = Ok (x?)",
      .expected = "'?' passes an error of the type str on, but the function gives result<i64, i64>" },
    { .source = "let f (x: result<i64, str>) (y: result<i64, i64>) = Ok (x? + y?)",
      .expected = "'?' passes an error of the type i64 on" },
    { .source = "let f x = (let y = x? in Ok (y + 1))", .expected = "the type of this is not known" },
    { .source = "let f (x: i64) = Some (x?)", .expected = "'?' needs an option or a result, got i64" },
    { .source =
          "let f (x: option<i64>): option<i64> =\n    let g = fun (y: i64): i64 -> y + x?\n    Some (g 1)",
      .expected = "'?' passes None on, but the function gives i64" },
    { .source = "let f (x: option<i64>): option<i64> =\n    try 1 finally println (x?)\n    x",
      .expected = "'?' cannot be used in a 'finally' part" },
    { .source = "let f (r: result<i64, str>) = try r with | Error _ -> \"a\"",
      .expected = "the branches have different types: i64 and str" },
    { .source = "let f (r: result<i64, str>) = try r with | None -> 1",
      .expected = "expected result<i64, str>, got option" },
    { .source = "let f (r: result<i64, str>) = try r with | Error e -> e + 1",
      .expected = "expected str, got i64" },
    { .source = "let f x = try x with | None -> 1", .expected = "the type of this is not known" },
    { .source = "let f (x: i64) = try x with | None -> 1",
      .expected = "nothing in this 'try' can fail; its type is i64 -> remove the 'try'" },
    { .source = "let f (x: option<i64>) (y: result<i64, str>) = try x? + y? with | None -> 1",
      .expected = "'?' passes an error of the type str on, but the 'try' handles option<" },
    { .source = "let f (x: option<i64>) (y: result<i64, str>) = try (let a = x? in y) with | None -> 1",
      .expected = "but its body gives result<i64, str>" },
    { .source = "let f (x: i64) = (try x finally 1)", .expected = "expected unit, got i64" },
    { .source = "let f (x: i64) = x ?| 0", .expected = "'?|' needs an option or a result, got i64" },
    { .source = "let f x = x ?| 0", .expected = "the type of this is not known" },
    { .source = "let xs = [1]\nlet x = xs |> head ?| 0", .expected = "-> write (xs |> head) ?| 0" },
    { .source = "let x = [1] |> tail |> head ?| 0", .expected = "-> write (… |> head) ?| 0" },
    { .source = "let f (x: option<i64>) = x ?| \"a\"",
      .expected = "the branches have different types: i64 and str" },
    { .source = "let f (x: option<i64>): str = x ?| \"a\"", .expected = "expected str, got i64" },
    { .source = "let f (x: Error) = x?.code", .expected = "'?.' needs an option, got Error" },
    { .source = "let f (x: option<Error>) = x?.cod", .expected = "'Error' has no field 'cod'" },
    { .source = "let f x = x?.code", .expected = "the type of this is not known" },
    { .source = "let use x = 1",
      .expected = "'let use' is for a value that must be closed, and this is i64 -> write 'let'" },
    { .source = "let manual x = \"a\"",
      .expected = "'let manual' is for a value that must be closed, and this is str -> write 'let'" },
    { .source = "let use f x = x", .expected = "'let use' is for a value that must be closed" },
});

/// Functions that a `?` or a failing command leaves, although their result has a condition.
constexpr auto ConditionSamples = std::to_array<Sample>({
    { .source = "let f (r: result<i64, Error>): R = (let n = r? in R (Ok n))",
      .expected = "'?' cannot give a value of the type 'R'" },
    { .source = "let f (o: option<i64>): O =\n    let n = o?\n    O (Some n)",
      .expected = "'?' cannot give a value of the type 'O'" },
    { .source = "let f (r: result<i64, Error>): R2 =\n    let n = r?\n    R2 (R (Ok n))",
      .expected = "'?' cannot give a value of the type 'R2'" },
    { .source = "let f (r: result<i64, Error>): G<i64> =\n    let n = r?\n    G (Ok n)",
      .expected = "'?' cannot give a value of the type 'G<i64>'" },
    { .source = "let f = fun (r: result<i64, Error>): R -> (let n = r? in R (Ok n))",
      .expected = "'?' cannot give a value of the type 'R'" },
    { .source = "let run (g: unit -> R) = g ()\nlet f (r: result<i64, Error>) = run (fun () -> (let n = r? "
                "in R (Ok n)))",
      .expected = "'?' cannot give a value of the type 'R'" },
    { .source = "let f (): R =\n    & a\n    R (Ok 1)",
      .expected = "a failing command cannot give a value of the type 'R'" },
    { .source = "let f (): R2 =\n    if true then & a\n    R2 (R (Ok 1))",
      .expected = "a failing command cannot give a value of the type 'R2'" },
    { .source = "let f = fun (): R ->\n    & a\n    R (Ok 1)",
      .expected = "a failing command cannot give a value of the type 'R'" },
});

/// @return A sample behind the declarations.
[[nodiscard]] std::string withTypes(std::string_view source)
{
    return std::format("{}{}", Types, source);
}

} // namespace

TEST_CASE("Inference of what can fail: a value that must be closed")
{
    auto const head = std::string_view { "let f (h: FileHandle) =\n    " };
    CHECK(lastType(std::format("{}let use x = h\n    x == x |> ignore", head)).contains("compared"));
    CHECK(lastType(std::format("{}let use x = h\n    1", head)) == "FileHandle -> i64");
    CHECK(lastType(std::format("{}let manual x = h\n    1", head)) == "FileHandle -> i64");
    CHECK_THAT(typeErrorsIn("let f () =\n    let use h = File.open \"a\" \"r\"\n    1"),
               ContainsSubstring("take the value out with '?'"));
}

TEST_CASE("Inference of what can fail: the type of a definition")
{
    auto const sample = GENERATE(from_range(TypeSamples));
    CAPTURE(sample.source);
    CHECK(lastType(withTypes(sample.source)) == sample.expected);
}

TEST_CASE("Inference of what can fail: errors")
{
    auto const sample = GENERATE(from_range(ErrorSamples));
    CAPTURE(sample.source);
    auto const messages = typeErrorsIn(withTypes(sample.source));
    CHECK_THAT(messages, ContainsSubstring(std::string { sample.expected }));
    CHECK(std::ranges::count(messages, '\n') == 1);
}

TEST_CASE("Inference of what can fail: a failure is not given as a type with a condition")
{
    auto const declarations =
        std::string { "type R = result<i64, Error> where self.isOk\ntype R2 = R where true\n"
                      "type O = option<i64> where self.isSome\n"
                      "type G<'a> = result<'a, Error> where self.isOk\n" };
    SECTION("errors")
    {
        auto const sample = GENERATE(from_range(ConditionSamples));
        CAPTURE(sample.source);
        auto const messages = typeErrorsIn(declarations + std::string { sample.source });
        CHECK_THAT(messages,
                   ContainsSubstring(std::string { sample.expected } + ", its condition has to be checked"));
        CHECK_THAT(messages, ContainsSubstring("use 'match', with "));
        CHECK(std::ranges::count(messages, '\n') == 1);
    }
    SECTION("a 'try' inside the function handles it")
    {
        CHECK(
            lastType(declarations + "let f (r: result<i64, Error>): R = R (Ok (try r? with | Error _ -> 1))")
            == "result<i64, Error> -> R");
        CHECK(lastType(declarations
                       + "let f (): R =\n    try & a\n    with\n    | Error _ -> println 1\n    R (Ok 1)")
              == "unit -> R");
        CHECK(lastType(declarations + "let f (r: R) = Ok (r?)") == "R -> result<i64, Error>");
        CHECK(lastType(declarations + "let f (r: R) = (try r with | Error _ -> 1)") == "R -> i64");
    }
}
