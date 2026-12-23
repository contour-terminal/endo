// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <array>
#include <format>
#include <string>
#include <string_view>

#include <frontend/check/TestInference.hpp>

using namespace endo::frontend;
using namespace endo::frontend::testing;
using Catch::Generators::from_range;

namespace
{

/// Declarations that the samples use.
constexpr auto Types = std::string_view { "type Port = i64 where self >= 1\n" };

/// A source behind the declarations, and the type of its last definition or everything that is reported.
struct Sample
{
    std::string_view source;
    std::string_view expected;
};

constexpr auto TypeSamples = std::to_array<Sample>({
    // lazy
    { .source = "let x = lazy 42", .expected = "lazy<i64>" },
    { .source = "let x: lazy<u8> = lazy 42", .expected = "lazy<u8>" },
    { .source = "let x = force (lazy \"a\")", .expected = "str" },
    { .source = "let f x = lazy (x + 1)", .expected = "i64 -> lazy<i64>" },
    { .source = "let f x = lazy x", .expected = "'a -> lazy<'a>" },
    { .source = "let f (p: Port): lazy<i64> = lazy p", .expected = "Port -> lazy<i64>" },
    { .source = "let x = lazy (fun (o: option<i64>) -> Some (o? + 1))",
      .expected = "lazy<option<i64> -> option<i64>>" },

    // seq
    { .source = "let s = seq { yield 1; yield 2 }", .expected = "seq<i64>" },
    { .source = "let s: seq<bigint> = seq { yield 1 }", .expected = "seq<bigint>" },
    { .source = "let s: seq<str> = seq { }", .expected = "seq<str>" },
    { .source = "let f (x: u8) = seq { yield 1; yield x }", .expected = "u8 -> seq<u8>" },
    { .source = "let f (x: u8) = seq { yield! [1; 2]; yield x }", .expected = "u8 -> seq<u8>" },
    { .source = "let f s = seq { yield 1; yield! s }", .expected = "seq<i64> -> seq<i64>" },
    { .source = "let f (s: seq<'a>) (l: list<'a>) = seq { yield! s; yield! l }",
      .expected = "seq<'a> -> list<'a> -> seq<'a>" },
    { .source = "let rec from (n: i64) = seq { yield n; yield! from (n + 1) }",
      .expected = "i64 -> seq<i64>" },
    { .source = "let f (p: Port) (n: i64) = seq { yield p; yield n }",
      .expected = "Port -> i64 -> seq<i64>" },
    { .source = "let f (p: Port) = seq { yield p }", .expected = "Port -> seq<Port>" },
    { .source = "let f (s: seq<Port>) (n: i64) = seq { yield n; yield! s }",
      .expected = "seq<Port> -> i64 -> seq<i64>" },
    { .source = "let s = seq { yield seq { yield \"a\" } }", .expected = "seq<seq<str>>" },
    { .source = "let s = seq { yield (fun x -> x + 1) }", .expected = "seq<i64 -> i64>" },
    { .source = "let f (xs: list<i64>) =\n    seq {\n        for x in xs do\n            if x > 1 then\n"
                "                yield x\n            else\n                yield! [x; x]\n    }",
      .expected = "list<i64> -> seq<i64>" },
    { .source = "let f (o: option<str>) =\n    seq {\n        match o with\n        | Some x -> yield x\n"
                "        | None -> ()\n    }",
      .expected = "option<str> -> seq<str>" },
    { .source = "let f (s: seq<i64>) =\n    let mut n = 0\n    for x in s do n <- n + x\n    n",
      .expected = "seq<i64> -> i64" },

    // Comprehensions
    { .source = "let xs = [for x in [1; 2] -> x * 2]", .expected = "list<i64>" },
    { .source = "let xs: list<u8> = [for _ in [1; 2] -> 3]", .expected = "list<u8>" },
    { .source = "let f xs = [for (a, b) in xs when a > 1 -> b]", .expected = "list<(i64, 'a)> -> list<'a>" },
    { .source = "let f (s: seq<'a>) = [for x in s -> (x, 1)]", .expected = "seq<'a> -> list<('a, i64)>" },
    { .source = "let f n = [for a in 1..n -> for b in 1..a -> (a, b)]",
      .expected = "i64 -> list<(i64, i64)>" },
    { .source = "let f (xs: list<option<i64>>) = Some [for x in xs -> x?]",
      .expected = "list<option<i64>> -> option<list<i64>>" },
    { .source = "let f (ps: list<Port>): list<i64> = [for p in ps -> p]",
      .expected = "list<Port> -> list<i64>" },
});

constexpr auto YieldPlace = std::string_view {
    "'yield' must be a line of its own in a 'seq', or in an 'if', 'match' or loop there, and "
    "not inside a lambda"
};

constexpr auto ErrorSamples = std::to_array<Sample>({
    { .source = "let f c = seq { if c then yield 1 else 5 }",
      .expected =
          "2:40 the branches have different types: unit and i64 -> write 'yield' in front of the value\n" },
    { .source = "let f c = seq {\n    match c with\n    | true -> 5\n    | false -> yield 1\n}",
      .expected =
          "5:16 the branches have different types: i64 and unit -> write 'yield' in front of the value\n" },
    { .source = "let x: lazy<str> = lazy 1",
      .expected = "2:25 expected str, got i64 -> convert it with 'toText'\n" },
    { .source = "let f (o: option<i64>) = Some (lazy (o?))",
      .expected = "2:38 '?' cannot be used in a 'lazy' -> use 'match'\n" },
    { .source = "let f (o: option<i64>) = Some (seq { yield o? })",
      .expected = "2:44 '?' cannot be used in a 'seq' -> use 'match'\n" },
    { .source = "let s = seq { yield 1; yield \"a\" }", .expected = "2:30 expected i64, got str\n" },
    { .source = "let s = seq { yield \"a\"; yield! [1] }",
      .expected = "2:33 expected list<str>, got list<i64>\n" },
    { .source = "let f (s: seq<i64>) = seq { yield \"a\"; yield! s }",
      .expected = "2:47 expected seq<str>, got seq<i64>\n" },
    { .source = "let s = seq { yield! 1 }",
      .expected = "2:22 'yield!' needs a sequence or a list, got i64 -> write 'yield'\n" },
    { .source = "let s = seq { 1 }",
      .expected = "2:15 a 'seq' gives its elements with 'yield' -> write 'yield' in front of it\n" },
    { .source = "let s: seq<Port> = seq { yield 80 }",
      .expected = "2:32 expected Port, got i64 -> convert it with 'Port'\n" },
    { .source = "let xs = [for x in 5 -> x]", .expected = "2:20 expected list<'a>, got i64\n" },
    { .source = "let xs = [for x in [1] when x -> x]", .expected = "2:29 expected bool, got i64\n" },
    { .source = "let xs: list<str> = [for x in [1] -> x]",
      .expected = "2:38 expected str, got i64 -> convert it with 'toText'\n" },
    { .source = "let f (s: seq<i64>) = s == s",
      .expected = "2:23 values of the type seq<i64> cannot be compared\n" },
});

/// Places where a `yield` cannot stand, each with its line and column.
constexpr auto PlaceSamples = std::to_array<Sample>({
    { .source = "yield 1", .expected = "2:1" },
    { .source = "let f () =\n    yield 1", .expected = "3:5" },
    { .source = "let s = seq {\n    yield 1\n    [1] |> each (fun x ->\n        yield x)\n}",
      .expected = "5:9" },
    { .source = "let s = seq {\n    let f x =\n        yield x\n    yield 1\n    f 1\n}", .expected = "4:9" },
    { .source = "let s = seq {\n    let u =\n        yield 2\n    yield 1\n    u\n}", .expected = "4:9" },
    { .source = "let s = seq {\n    force (lazy { yield 2 })\n}", .expected = "3:19" },
    { .source = "let s = seq {\n    try\n        yield 1\n    finally\n        ()\n}", .expected = "4:9" },
    { .source = "let s = seq {\n    if { yield 1; true } then yield 2\n}", .expected = "3:10" },
});

} // namespace

TEST_CASE("Types of lazy values, sequences and comprehensions")
{
    auto const& sample = GENERATE(from_range(TypeSamples));
    CAPTURE(sample.source);
    CHECK(lastType(std::string { Types }.append(sample.source)) == sample.expected);
}

TEST_CASE("Mistakes in lazy values, sequences and comprehensions")
{
    auto const& sample = GENERATE(from_range(ErrorSamples));
    CAPTURE(sample.source);
    CHECK(typeErrorsIn(std::string { Types }.append(sample.source)) == sample.expected);
}

TEST_CASE("A 'yield' only stands where the sequence itself runs")
{
    auto const& sample = GENERATE(from_range(PlaceSamples));
    CAPTURE(sample.source);
    CHECK(typeErrorsIn(std::string { Types }.append(sample.source))
          == std::format("{} {}{}\n",
                         sample.expected,
                         YieldPlace,
                         sample.source.contains("try\n")
                             ? " -> collect the elements in a list and yield them behind the 'try'"
                             : ""));
}
