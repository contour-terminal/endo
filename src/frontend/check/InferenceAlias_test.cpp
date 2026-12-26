// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>

#include <frontend/check/ProcessorTime_testing.hpp>
#include <frontend/check/TestInference.hpp>

using namespace endo::frontend;
using namespace endo::frontend::testing;
using Catch::Generators::from_range;
using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::Equals;

namespace
{

/// Declarations that the samples use.
constexpr auto Types = std::string_view { "type Port = i64 where self >= 1 && self <= 65535\n"
                                          "type Low = Port where self < 1024\n"
                                          "type Vec<'a, 'n: bigint> = list<'a> where length self == 'n\n"
                                          "type Index<'n: bigint> = i64 where self >= 0 && self < 'n\n"
                                          "type Word = str where self != \"\"\n"
                                          "type Step = (i64 -> i64) where true\n"
                                          "type Box<'a> = { item: 'a }\n"
                                          "type Cell<'a> = { content: ref<'a> }\n"
                                          "type Server = | Server of port: Port\n"
                                          "let low (p: Port) = p\n"
                                          "let larger a b = if a > b then a else b\n"
                                          "let c = true\n" };

/// A source behind the declarations, and the type of its last definition or a part of the message.
struct Sample
{
    std::string_view source;
    std::string_view expected;
};

constexpr auto TypeSamples = std::to_array<Sample>({
    // Conversions
    { .source = "let p = Port 80", .expected = "Port" },
    { .source = "let p = tryPort 80", .expected = "option<Port>" },
    { .source = "let v = Vec [1; 2]", .expected = "Vec<i64>" },
    { .source = "let xs = map Port [1; 2]", .expected = "list<Port>" },
    { .source = "let l = Low (Port 80)", .expected = "Low" },
    // A value keeps its type.
    { .source = "let q = low (Port 80)", .expected = "Port" },
    { .source = "let q = let p = Port 80 in p", .expected = "Port" },
    { .source = "let xs = [Port 1; Port 2]", .expected = "list<Port>" },
    { .source = "let m = larger (Port 1) (Port 2)", .expected = "Port" },
    // It can be used as its base type.
    { .source = "let n: i64 = Port 80", .expected = "i64" },
    { .source = "let n: i64 = Low (Port 80)", .expected = "i64" },
    { .source = "let p: Port = Low (Port 80)", .expected = "Port" },
    { .source = "let f (p: Port) = p + 1", .expected = "Port -> i64" },
    { .source = "let f (p: Port) = -p", .expected = "Port -> i64" },
    { .source = "let f (p: Port) = p * p", .expected = "Port -> i64" },
    { .source = "let f (p: Port) = p == 80", .expected = "Port -> bool" },
    { .source = "let f (p: Port) = 80 < p", .expected = "Port -> bool" },
    { .source = "let f (w: Word) = w + \"a\"", .expected = "Word -> str" },
    { .source = "let f (s: Step) = s 1", .expected = "Step -> i64" },
    { .source = "let f (v: Vec<i64, 3>) = v[0]", .expected = "Vec<i64> -> i64" },
    { .source = "let f (v: Vec<i64, 3>) = length v", .expected = "Vec<i64> -> i64" },
    { .source = "let f (p: Port) =\n    match p with\n    | 80 -> 1\n    | _ -> 2",
      .expected = "Port -> i64" },
    { .source = "let f (v: Vec<i64, 3>) =\n    match v with\n    | [] -> 0\n    | x :: _ -> x",
      .expected = "Vec<i64> -> i64" },
    { .source = "let f (s: Server) = s.port + 1", .expected = "Server -> i64" },
    // Containers of it, but no ref
    { .source = "let xs: list<i64> = [Port 1]", .expected = "list<i64>" },
    { .source = "let f (xs: list<Port>): list<i64> = xs", .expected = "list<Port> -> list<i64>" },
    { .source = "let f (x: option<(Port, str)>): option<(i64, str)> = x",
      .expected = "option<(Port, str)> -> option<(i64, str)>" },
    { .source = "let f (b: Box<Port>): Box<i64> = b", .expected = "Box<Port> -> Box<i64>" },
    { .source = "let f (g: i64 -> Port): Port -> i64 = g", .expected = "(i64 -> Port) -> Port -> i64" },
    { .source = "let xs = map (fun x -> x + 1) [Port 1]", .expected = "list<i64>" },
    { .source = "let double (x: i64) = x * 2\nlet xs = [Port 1] |> map double", .expected = "list<i64>" },
    { .source = "let n = Port 80 |> (fun x -> x + 1)", .expected = "i64" },
    { .source = "let m (l: Low) (p: Port) = larger l p", .expected = "Low -> Port -> Port" },
    { .source = "let f (l: Low) (p: Port) = [l; p]", .expected = "Low -> Port -> list<Port>" },
    { .source = "let f (g: Port -> Port) (h: Port -> i64) (p: Port) = [(g, 1); (h, p)]",
      .expected = "(Port -> Port) -> (Port -> i64) -> Port -> list<(Port -> i64, i64)>" },
    // Functions behind a dot
    { .source = "let tot (xs: list<i64>) = 1\nlet g (xs: list<Port>) = xs.tot",
      .expected = "list<Port> -> i64" },
    { .source = "let g (xs: list<Port>) = xs.sum", .expected = "list<Port> -> i64" },
    { .source = "let g (xs: list<(Port, Low)>) = (let f (ys: list<(i64, Port)>) = 1 in f xs)",
      .expected = "list<(Port, Low)> -> i64" },
    { .source = "let two (xs: list<(i64, Port)>) = 1\nlet g (xs: list<(Port, Low)>) = xs.two",
      .expected = "list<(Port, Low)> -> i64" },
    { .source = "let own (p: Port) = \"port\"\nlet g (p: Port) = p.own", .expected = "Port -> str" },
    { .source = "let plus (n: i64) (m: i64) = n + m\nlet g (l: Low) = l.plus 1", .expected = "Low -> i64" },
    // A function that does not take the value leaves nothing behind, and the next one is found.
    { .source = "let toText (x: (list<ref<i64>>, list<i64>)) = 1\n"
                "let g (p: Port) xs = (let n = ([ref p], xs).toText in (p :: xs, n))",
      .expected = "Port -> list<Port> -> (list<Port>, str)" },
    // A field comes before a function.
    { .source = "type Small = Box<i64> where true\nlet item x = \"function\"\nlet g (s: Small) = s.item",
      .expected = "Small -> i64" },
    // Several types meet.
    { .source = "let xs = [Port 1; 80]", .expected = "list<i64>" },
    { .source = "let xs = [80; Port 1]", .expected = "list<i64>" },
    { .source = "let xs = [Some (Port 1); None; Some 80]", .expected = "list<option<i64>>" },
    { .source = "let xs = [(Port 1, 1); (1, Port 1)]", .expected = "list<(i64, i64)>" },
    { .source = "let xs = Port 1 :: [80]", .expected = "list<i64>" },
    { .source = "let xs = 80 :: [Port 1]", .expected = "list<i64>" },
    { .source = "let xs = [Port 1] @ [80]", .expected = "list<i64>" },
    { .source = "let n = sum [Port 1; 80]", .expected = "i64" },
    { .source = "let m = larger (Port 1) 80", .expected = "i64" },
    { .source = "let m = larger 80 (Port 1)", .expected = "i64" },
    { .source = "let m = larger (Port 1) (Low (Port 2))", .expected = "Port" },
    { .source = "let x = if c then Port 1 else 80", .expected = "i64" },
    { .source = "let x = if c then 80 else Port 1", .expected = "i64" },
    { .source = "let x =\n    match c with\n    | true -> Port 1\n    | false -> 80", .expected = "i64" },
    { .source =
          "type Two =\n    | A of Port\n    | B of i64\nlet f t =\n    match t with\n    | A n | B n -> n",
      .expected = "Two -> i64" },
    { .source = "let rec f n = if n == 0 then Port 1 else if n == 1 then f 0 else 80",
      .expected = "i64 -> i64" },
    // Values as arguments of types
    { .source = "type W<'n: Index<9>> = i64 where true\nlet f (w: W<1>) = 1", .expected = "W -> i64" },
    { .source = "let zip (xs: Vec<'a, 'n>) (ys: Vec<'b, 'n>): Vec<('a, 'b), 'n> = unreachable",
      .expected = "Vec<'a> -> Vec<'b> -> Vec<('a, 'b)>" },
    { .source = "let at (xs: Vec<'a, 'n>) (i: Index<'n>): 'a = xs[i]", .expected = "Vec<'a> -> Index -> 'a" },
    { .source = "let f (xs: Vec<'a, 'n>) (ys: Vec<'a, 'm>): Vec<'a, ('n + 'm)> = unreachable",
      .expected = "Vec<'a> -> Vec<'a> -> Vec<'a>" },
    { .source = "let f (xs: Vec<i64, 'n>) (i: i64 where self < 'n) = i",
      .expected = "Vec<i64> -> i64 -> i64" },
});

constexpr auto ErrorSamples = std::to_array<Sample>({
    { .source = "let p: Port = 80", .expected = "expected Port, got i64 -> convert it with 'Port'" },
    { .source = "let p = low 80", .expected = "expected Port, got i64 -> convert it with 'Port'" },
    { .source = "let l: Low = Port 80", .expected = "expected Low, got Port -> convert it with 'Low'" },
    { .source = "let p = Port \"a\"", .expected = "expected i64, got str" },
    { .source = "let f (xs: list<i64>): list<Port> = xs", .expected = "expected list<Port>, got list<i64>" },
    { .source = "let f (g: Port -> i64): i64 -> i64 = g",
      .expected = "expected i64 -> i64, got Port -> i64" },
    // Through a ref, a value without the condition could be written.
    { .source = "let f (r: ref<Port>): ref<i64> = r", .expected = "expected ref<i64>, got ref<Port>" },
    { .source = "let f (r: list<ref<Port>>): list<ref<i64>> = r", .expected = "got list<ref<Port>>" },
    { .source = "let f (r: Cell<Port>): Cell<i64> = r", .expected = "expected Cell<i64>, got Cell<Port>" },
    { .source = "let r = ref (Port 1)\nlet f () = r <- 80", .expected = "expected Port, got i64" },
    { .source = "let xs = [ref (Port 1); ref 1]", .expected = "expected ref<Port>, got ref<i64>" },
    { .source = "let same = Step (fun x -> x) == Step (fun x -> x)", .expected = "cannot be compared" },
    { .source = "let xs = [Port 1; \"a\"]", .expected = "expected Port, got str" },
    { .source = "let f (c: Cell<Port>) = [c.content; ref 80]",
      .expected = "expected ref<Port>, got ref<i64>" },
    { .source = "let f g = (g (Port 1), g 80)", .expected = "expected Port, got i64" },
    { .source = "let tot (xs: list<ref<i64>>) = 1\nlet g (xs: list<ref<Port>>) = xs.tot",
      .expected = "has no field 'tot'" },
    { .source = "type U =\n    | A of i64\n    | B of Port\nlet f u: Port =\n    match u with\n    | A x | B "
                "x -> x",
      .expected = "expected Port, got i64" },
    { .source = "type U =\n    | A of i64\n    | B of Port\nlet f u: Port =\n    match u with\n    | B x | A "
                "x -> x",
      .expected = "expected Port, got i64" },
    { .source = "let f (r: ref<(i64 -> i64)>) = 1",
      .expected = "cannot hold a function, and this has the type i64 -> i64" },
    { .source = "type Run = { run: ref<list<Step>> }", .expected = "cannot hold a function" },
    { .source = "let g (p: Port) = p.missing", .expected = "'Port' has no field 'missing'" },
    // Declarations
    { .source = "type Loop = list<Loop> where true", .expected = "the type 'Loop' is made of itself" },
    { .source = "type One = list<Two> where true\ntype Two = option<One> where true",
      .expected = "the type 'One' is made of itself" },
    { .source = "type User = list<Loop> where true\ntype Loop = option<Loop> where true",
      .expected = "the type 'Loop' is made of itself" },
    { .source = "type Bad = list<'a> where true", .expected = "write type Bad<'a>" },
    { .source = "let f (v: Vec<i64>) = 1", .expected = "needs 2 type arguments, but 1 is given" },
    { .source = "let f (v: Vec<i64, i64>) = 1", .expected = "a value is needed here, and this is a type" },
    { .source = "let f (v: list<3>) = 1", .expected = "a type is needed here, and this is a value" },
    { .source = "let f (v: Vec<i64, 'n>) (w: Vec<i64, ('n == 1)>) = 1",
      .expected = "expected bigint, got bool" },
    { .source = "let r = Box 1", .expected = "'Box' is a type, not a function" },
});

/// @return A sample behind the declarations.
[[nodiscard]] std::string withTypes(std::string_view source)
{
    return std::format("{}{}", Types, source);
}

} // namespace

TEST_CASE("Inference of types with a condition: the type of a definition")
{
    auto const sample = GENERATE(from_range(TypeSamples));
    CAPTURE(sample.source);
    CHECK(lastType(withTypes(sample.source)) == sample.expected);
}

TEST_CASE("Inference of types with a condition: errors")
{
    auto const sample = GENERATE(from_range(ErrorSamples));
    CAPTURE(sample.source);
    auto const messages = typeErrorsIn(withTypes(sample.source));
    CHECK_THAT(messages, ContainsSubstring(std::string { sample.expected }));
    CHECK(std::ranges::count(messages, '\n') == 1);
}

TEST_CASE("Inference of types with a condition: conditions are inferred like other code")
{
    CHECK(lastType("type Even = i64 where self % 2 == 0\nlet e = Even 2") == "Even");
    CHECK(typeErrorsIn("type Even = i64 where self\nlet e = Even 2") == "1:23 expected bool, got Even\n");
    CHECK(lastType("let f (x: i64 where self > 0) = x") == "i64 -> i64");
    CHECK(typeErrorsIn("let f (x: i64 where self) = x") == "1:21 expected bool, got i64\n");
    CHECK(lastType("type Span = { low: i64; high: i64 } where self.low < 9\nlet f (s: Span) = s.low")
          == "Span -> i64");
    CHECK(typeErrorsIn("type Span = { low: i64; high: i64 } where self.lo")
          == "1:43 'Span' has no field 'lo'\n");
}

TEST_CASE("Inference of types with a condition: expressions have the base type")
{
    auto const result = inferred(withTypes("let f (xs: Vec<Port, 'n>) = Some (ref xs)"));
    REQUIRE(result.diagnostics.empty());
    auto const& let = std::get<syntax::Let>(result.file.resolved.file.statements.back()->node);
    auto const type = result.file.typeOf.at(let.bindings.front().body->id);
    CHECK(toString(Scheme { .types = result.file.types, .type = type, .variables = {} })
          == "option<ref<list<i64>>>");
}

TEST_CASE("Inference of types with a condition: type arguments have the base type")
{
    auto const result = inferred(withTypes("let id x = x\nlet y = id (Port 1)"));
    REQUIRE(result.diagnostics.empty());
    auto const& let = std::get<syntax::Let>(result.file.resolved.file.statements.back()->node);
    auto const& call = std::get<syntax::Call>(let.bindings.front().body->node);
    auto const& arguments = result.file.typeArguments.at(call.callee->id);
    REQUIRE(arguments.size() == 1);
    CHECK(toString(Scheme { .types = result.file.types, .type = arguments.front(), .variables = {} })
          == "i64");
}

TEST_CASE("Inference of types with a condition: the time grows with the size of the file")
{
    auto const sourceWith = [](std::size_t count) {
        auto source = std::string { Types } + "let xs = [";
        for ([[maybe_unused]] auto const index: std::views::iota(std::size_t { 0 }, count))
            source += "Port 1; 80; ";
        source += "Port 2]\n";
        for (auto const index: std::views::iota(std::size_t { 0 }, count / 10))
            source += std::format("type T{} = (Port, list<Port>) where true\n", index);
        return source + "let f (x: T1): i64 = 1\n";
    };
    auto const small = sourceWith(1000);
    auto const large = sourceWith(4000);
    REQUIRE(typeErrorsIn(large).empty());
    CHECK(isTrueOnce([&] {
        return timeOf([&] { std::ignore = inferred(large); })
               < 10 * timeOf([&] { std::ignore = inferred(small); });
    }));
}

TEST_CASE("Inference of types with a condition: a base type that is too large is an error")
{
    auto source = std::string { "type T0 = i64 where true\n" };
    for (auto const index: std::views::iota(1, 100))
        source += std::format("type T{0} = (T{1}, T{1}) where true\n", index, index - 1);
    CHECK_THAT(typeErrorsIn(source + "let f (x: T99) = x"), ContainsSubstring("too large"));
}

TEST_CASE("Inference of types with a condition: nested generic types that grow are found in time")
{
    // Each type has two different types of the one before in it, so there is nothing that they share.
    auto const sourceWith = [](std::size_t count) {
        auto source = std::string { "type A0<'a> = 'a where true\n" };
        for (auto const index: std::views::iota(std::size_t { 1 }, count))
            source +=
                std::format("type A{0}<'a> = (A{1}<'a>, A{1}<list<'a>>) where true\n", index, index - 1);
        return source + std::format("let f (x: A{}<i64>) = x.fst\n", count - 1);
    };
    CHECK(typeErrorsIn(sourceWith(8)).empty());
    auto const messages = typeErrorsIn(sourceWith(40));
    CHECK_THAT(messages, ContainsSubstring("the type of this is too large"));
    CHECK(std::ranges::count(messages, '\n') == 1);

    // Many uses do not take much longer than one.
    auto many = sourceWith(40);
    for (auto const index: std::views::iota(0, 200))
        many += std::format("let g{} (x: A39<i64>) = x.snd.fst\n", index);
    CHECK(timeOf([&] { std::ignore = inferred(many); }) < 10);
}

TEST_CASE("Inference of types with a condition: the time grows with the length of a chain")
{
    // Each type is made of another one, declared in front of it or behind it.
    auto const step = GENERATE(-1, 1);
    auto const sourceWith = [&](int count) {
        auto source = std::string {};
        for (auto const index: std::views::iota(0, count))
        {
            auto const next = index + step;
            auto const isLast = next < 0 || next == count;
            source += std::format("type T{} = {} where true\n",
                                  index,
                                  isLast ? std::string { "i64" } : std::format("T{}", next));
        }
        return source
               + std::format(
                   "let f (x: T{}): i64 = x\nlet g (x: T{}) = x < x\n", step < 0 ? count - 1 : 0, count / 2);
    };
    auto const small = sourceWith(1000);
    auto const large = sourceWith(4000);
    REQUIRE(typeErrorsIn(large).empty());
    // Linear would be 4 times as long, quadratic 16 times.
    CHECK(isTrueOnce([&] {
        return timeOf([&] { std::ignore = inferred(large); })
               < 10 * timeOf([&] { std::ignore = inferred(small); });
    }));
}

TEST_CASE("Inference of types with a condition: deep types need no deep calls")
{
    auto source = std::string { "type T0 = i64 where true\n" };
    for (auto const index: std::views::iota(1, 20'000))
        source += std::format("type T{} = list<T{}> where true\n", index, index - 1);
    CHECK_THAT(typeErrorsIn(source + "let f (x: T19999) = x"), ContainsSubstring("too large"));
}

TEST_CASE("Inference of types with a condition: of two types with one name, the first one counts")
{
    // The second one is an error in the names, and nothing else is.
    auto const* const second = GENERATE("type U = { a: str }",
                                        "type U<'a> = { a: 'a }",
                                        "type U =\n    | One of i64",
                                        "type U<'a> = 'a where true");
    CAPTURE(second);
    auto const source = std::format("type U = i64 where self > 0\n{}\nlet f (x: U): i64 = x + 1\nlet g () = "
                                    "f (U 1)\nlet h (x: U) = x < U 2\n",
                                    second);
    CHECK_THAT(typeErrorsIn(source), Equals("2:6 the type 'U' is defined twice -> write another name\n"));
}
