// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <array>
#include <format>
#include <string>
#include <string_view>

#include <frontend/check/TestInference.hpp>

using namespace endo::frontend;
using namespace endo::frontend::testing;
using Catch::Generators::from_range;
using Catch::Matchers::ContainsSubstring;

namespace
{

/// Declarations that the samples use.
constexpr auto Types = std::string_view {
    "type Shape =\n    | Circle of radius: f64\n    | Rect of width: f64 * height: f64\n    | Dot\n"
    "type Named =\n    | Cat of name: str\n    | Dog of name: str * age: i64\n"
    "type Tree<'a> =\n    | Leaf\n    | Node of 'a * Tree<'a> * Tree<'a>\n"
    "type Pick<'a, 'b> =\n    | First of 'a\n    | Second of 'b\n"
    "type Mixed =\n    | Number of it: i64\n    | Text of it: str\n"
    "type Job = | Job of (i64 -> i64)\n"
    "type Corner = | Corner of (i64, i64)\n"
};

/// A source behind the declarations, and the type of its last definition or a part of the message.
struct Sample
{
    std::string_view source;
    std::string_view expected;
};

constexpr auto TypeSamples = std::to_array<Sample>({
    // Cases as values and functions
    { .source = "let d = Dot", .expected = "Shape" },
    { .source = "let c = Circle 1.5", .expected = "Shape" },
    { .source = "let r = Rect (1.0, 2.0)", .expected = "Shape" },
    { .source = "let make = Rect", .expected = "(f64, f64) -> Shape" },
    { .source = "let leaf = Leaf", .expected = "Tree<'a>" },
    { .source = "let t = Node (1, Leaf, Leaf)", .expected = "Tree<i64>" },
    { .source = "let single x = Node (x, Leaf, Leaf)", .expected = "'a -> Tree<'a>" },
    { .source = "let xs = [First 1; Second \"a\"]", .expected = "list<Pick<i64, str>>" },
    { .source = "let xs = map Circle [1.0]", .expected = "list<Shape>" },
    { .source = "let same = Circle 1.0 == Dot", .expected = "bool" },
    // Fields that every case has
    { .source = "let nameOf (n: Named) = n.name", .expected = "Named -> str" },
    // match
    { .source =
          "let f s =\n    match s with\n    | Circle r -> r\n    | Rect (w, h) -> w * h\n    | Dot -> 0.0",
      .expected = "Shape -> f64" },
    { .source =
          "let rec size t =\n    match t with\n    | Leaf -> 0\n    | Node (_, l, r) -> 1 + size l + size r",
      .expected = "Tree<'a> -> i64" },
    { .source = "let f o =\n    match o with\n    | Some x when x > 0 -> x\n    | _ -> 0",
      .expected = "option<i64> -> i64" },
    { .source = "let f r =\n    match r with\n    | Ok x -> Some x\n    | Error _ -> None",
      .expected = "result<'a, 'b> -> option<'a>" },
    { .source = "let f x =\n    match x with\n    | 0 -> \"none\"\n    | _ -> \"some\"",
      .expected = "i64 -> str" },
    { .source = "let f xs =\n    match xs with\n    | [] -> 0\n    | [x] -> x\n    | x :: _ -> x + 1",
      .expected = "list<i64> -> i64" },
    { .source = "let rec last xs =\n    match xs with\n    | [x] -> Some x\n    | _ :: rest -> last rest\n   "
                " | [] -> None",
      .expected = "list<'a> -> option<'a>" },
    { .source = "let f p =\n    match p with\n    | First x | Second x -> x",
      .expected = "Pick<'a, 'a> -> 'a" },
    { .source = "let f o =\n    match o with\n    | Some 1 as whole -> whole\n    | other -> other",
      .expected = "option<i64> -> option<i64>" },
    { .source = "let f (n: Named) =\n    match n with\n    | Cat _ | Dog _ -> 1",
      .expected = "Named -> i64" },
    { .source = "let f c =\n    match c with\n    | Corner (a, b) -> a + b", .expected = "Corner -> i64" },
    { .source = "let f c =\n    match c with\n    | Corner both -> both",
      .expected = "Corner -> (i64, i64)" },
    { .source = "let f (j: Job) =\n    match j with\n    | Job run -> run 1", .expected = "Job -> i64" },
    { .source = "let f x: u8 =\n    match x with\n    | true -> 1\n    | false -> 2",
      .expected = "bool -> u8" },
    { .source = "let f = fun (Corner (a, _)) -> a", .expected = "Corner -> i64" },
});

constexpr auto ErrorSamples = std::to_array<Sample>({
    { .source = "let c = Circle \"a\"", .expected = "expected f64, got str" },
    { .source = "let c = Circle 1", .expected = "write 1.0" },
    { .source = "let r = Rect 1.0", .expected = "expected (f64, f64), got f64" },
    { .source = "let d = Dot 1", .expected = "this is no function" },
    { .source = "let t = Node (1, Node (\"a\", Leaf, Leaf), Leaf)", .expected = "got str" },
    { .source = "let same = Job (fun x -> x) == Job (fun x -> x)", .expected = "cannot be compared" },
    { .source = "let r = ref (Job (fun x -> x))", .expected = "cannot hold a function" },
    { .source = "let f (s: Shape) = s.radius",
      .expected = "not every case of 'Shape' has the field 'radius' -> use 'match'" },
    { .source = "let f (s: Shape) = s.size", .expected = "'Shape' has no field 'size'" },
    { .source = "let f (m: Mixed) = m.it", .expected = "the field 'it' has different types in the cases" },
    // Patterns
    { .source = "let f (s: str) =\n    match s with\n    | Some x -> 1\n    | None -> 2",
      .expected = "11:7 expected str, got option<" },
    { .source = "let f (s: Shape) =\n    match s with\n    | Rect (w, h, d) -> w\n    | _ -> 0.0",
      .expected = "the case 'Rect' holds 2 values -> write Rect (a, b)" },
    { .source = "let f (s: Shape) =\n    match s with\n    | Rect both -> 1\n    | _ -> 0",
      .expected = "the case 'Rect' holds 2 values -> write Rect (a, b)" },
    { .source = "let f (s: Shape) =\n    match s with\n    | Circle -> 1\n    | _ -> 0",
      .expected = "the case 'Circle' holds a value -> write Circle _" },
    { .source = "let f (s: Shape) =\n    match s with\n    | Dot x -> 1\n    | _ -> 0",
      .expected = "the case 'Dot' holds no value -> write Dot" },
    { .source = "let f (p: Pick<i64, str>) =\n    match p with\n    | First x | Second x -> 1",
      .expected = "'x' has different types in the alternatives: i64 and str" },
    { .source = "let f x =\n    match x with\n    | [a; \"b\"] -> a + 1\n    | _ -> \"\"",
      .expected = "expected str, got i64" },
    { .source = "let f x =\n    match x with\n    | 1 -> 1\n    | \"a\" -> 2\n    | _ -> 3",
      .expected = "expected i64, got str" },
    { .source = "let f x =\n    match x with\n    | 1 -> 1\n    | _ -> \"a\"",
      .expected = "the branches have different types: i64 and str" },
    { .source = "let f x: i64 =\n    match x with\n    | 1 -> 1\n    | _ -> \"a\"",
      .expected = "expected i64, got str" },
    { .source = "let f x =\n    match x with\n    | y when y + 1 -> 1\n    | _ -> 2",
      .expected = "expected bool, got i64" },
    // What a pattern names has one type.
    { .source = "let f o =\n    match o with\n    | Some g -> (g 1, g \"a\")\n    | None -> (1, 1)",
      .expected = "expected i64, got str" },
});

/// @return A sample behind the declarations.
[[nodiscard]] std::string withTypes(std::string_view source)
{
    return std::format("{}{}", Types, source);
}

} // namespace

TEST_CASE("Inference of unions: the type of a definition")
{
    auto const sample = GENERATE(from_range(TypeSamples));
    CAPTURE(sample.source);
    CHECK(lastType(withTypes(sample.source)) == sample.expected);
}

TEST_CASE("Inference of unions: errors")
{
    auto const lines = std::ranges::count(Types, '\n');
    auto const sample = GENERATE(from_range(ErrorSamples));
    CAPTURE(sample.source);
    // "11:" stands for the third line of a sample.
    auto const messages = typeErrorsIn(withTypes(sample.source));
    auto expected = std::string { sample.expected };
    if (expected.starts_with("11:"))
        expected = std::format("{}:{}", lines + 3, expected.substr(3));
    CHECK_THAT(messages, ContainsSubstring(expected));
    CHECK(std::ranges::count(messages, '\n') == 1);
}

TEST_CASE("Inference of unions: a type can be used before its declaration")
{
    CHECK(lastType("type A = | A of B\ntype B = | B of i64\nlet a = A (B 1)") == "A");
}

TEST_CASE("Inference of unions: a limit is found through other types")
{
    CHECK_THAT(typeErrorsIn("type A = | A of list<B>\ntype B = | B of C\ntype C = { run: i64 -> i64 }\n"
                            "let f (x: A) y = x == y"),
               ContainsSubstring("values of the type A cannot be compared"));
}

TEST_CASE("Inference of unions: a case can be written with its type or module")
{
    constexpr auto Declarations =
        std::string_view { "module M =\n    type Inner =\n        | One of i64\n        | Two of i64 * str\n"
                           "        | Three\n"
                           "type One = | Only of i64\ntype Two = | Both of i64 * str\n" };
    auto const sample = GENERATE(from_range(std::to_array<Sample>({
        // match
        { .source =
              "let f s =\n    match s with\n    | M.One n -> n\n    | M.Two (n, _) -> n\n    | M.Three -> 0",
          .expected = "M.Inner -> i64" },
        { .source = "let f s =\n    match s with\n    | M.Inner.One n | M.Inner.Two (n, _) -> n\n    | "
                    "M.Inner.Three -> 0",
          .expected = "M.Inner -> i64" },
        { .source = "let f s =\n    match s with\n    | One.Only n as all -> (n, all)",
          .expected = "One -> (i64, One)" },
        { .source = "let f s =\n    match s with\n    | [One.Only n] -> n\n    | One.Only n :: _ -> n\n    | "
                    "_ -> 0",
          .expected = "list<One> -> i64" },
        // Parameters, let, lambdas and for
        { .source = "let f (One.Only n) = n", .expected = "One -> i64" },
        { .source = "let f (Two.Both (n, s)) = (s, n)", .expected = "Two -> (str, i64)" },
        { .source = "let f x =\n    let (One.Only n) = x\n    n", .expected = "One -> i64" },
        { .source = "let f x =\n    let (Two.Both (_, s)) = x\n    s", .expected = "Two -> str" },
        { .source = "let f = fun (One.Only n) -> n", .expected = "One -> i64" },
        { .source = "let f = fun (Two.Both (_, s)) -> s", .expected = "Two -> str" },
        { .source = "let f xs =\n    for One.Only n in xs do\n        println (n + 1)",
          .expected = "list<One> -> unit" },
        { .source = "let f xs =\n    for Two.Both (n, _) in xs do\n        println (n + 1)",
          .expected = "list<Two> -> unit" },
        // try
        { .source = "let f (r: result<i64, One>) = try r with | Error (One.Only n) -> n",
          .expected = "result<i64, One> -> i64" },
    })));
    CAPTURE(sample.source);
    CHECK(lastType(std::format("{}{}", Declarations, sample.source)) == sample.expected);
}

TEST_CASE("Inference of unions: errors in a case with its type")
{
    CHECK_THAT(typeErrorsIn("type T = | A of i64 * i64\nlet f (T.A x) = 1"),
               ContainsSubstring("the case 'T.A' holds 2 values -> write T.A (a, b)"));
    CHECK_THAT(typeErrorsIn("type T = | A of i64\nlet f (T.A) = 1"),
               ContainsSubstring("the case 'T.A' holds a value -> write T.A _"));
}

TEST_CASE("Inference of unions: a definition in the type of a value parameter")
{
    // It adds a list of names with a tick while those around it are being read. How deep the second use is
    // decides whether the lists move.
    auto const declaration =
        std::string { "type I<'n: bigint> = i64 where true\n"
                      "type V<'a, 'n: I<(1 + (let x: bigint = 1 in x))>> = list<'a> where true\n" };
    CHECK(typeErrorsIn(declaration + "let f (v: V<i64, 'k>) = 1").empty());
    CHECK(typeErrorsIn(declaration
                       + "let f () =\n    let g () =\n        let h (v: V<i64, 'k>) = 1\n        h\n    g")
              .empty());
}

TEST_CASE("Inference of unions: a mistake in the type of a value parameter is reported once")
{
    CHECK(typeErrorsIn("type I<'n: bigint> = i64 where true\ntype V<'n: I<(1 == 1)>> = i64 where true\n"
                       "let f (v: V<'k>) = 1")
          == "2:15 expected bigint, got bool\n");
}
