// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <frontend/check/TestInference.hpp>
#include <frontend/syntax/TestCorpus.hpp>

using namespace endo::frontend;
namespace typedtree = endo::typedtree;
using Catch::Matchers::ContainsSubstring;
using testing::inferred;
using testing::lastType;
using testing::typeErrorsIn;

namespace
{

/// A source and the type of its last function or value.
struct TypeSample
{
    std::string_view source;
    std::string_view type;
};

constexpr auto TypeSamples = std::to_array<TypeSample>({
    // Literals
    { .source = "let x = 42", .type = "i64" },
    { .source = "let x = 1.5", .type = "f64" },
    { .source = "let x = 1e3", .type = "f64" },
    { .source = "let x: f32 = 1.5", .type = "f32" },
    { .source = "let x: u8 = 42", .type = "u8" },
    { .source = "let x: bigint = 99999999999999999999999", .type = "bigint" },
    { .source = "let y = -9223372036854775808", .type = "i64" },
    { .source = "let s = 5MB", .type = "Size" },
    { .source = "let t = 1.5h", .type = "TimeSpan" },
    { .source = "let s = \"a\"", .type = "str" },
    { .source = "let b = true", .type = "bool" },
    { .source = "let u = ()", .type = "unit" },
    // Arithmetic
    { .source = "let f (x: u8) = x + 5", .type = "u8 -> u8" },
    { .source = "let f (x: u8) = 5 + x", .type = "u8 -> u8" },
    { .source = "let add x y = x + y", .type = "i64 -> i64 -> i64" },
    { .source = "let half x = x / 2.0", .type = "f64 -> f64" },
    { .source = "let f x = -x", .type = "i64 -> i64" },
    { .source = "let f (x: f32) = -(x * 2.0)", .type = "f32 -> f32" },
    { .source = "let p (x: bigint) = x ** 2", .type = "bigint -> bigint" },
    { .source = "let greet name = \"Hi \" + name", .type = "str -> str" },
    { .source = "let greet name = name + \"!\"", .type = "str -> str" },
    { .source = "let x = f64 3 + 0.5", .type = "f64" },
    { .source = "let xs = map u8 [1; 2]", .type = "list<u8>" },
    { .source = "let x: list<u8> = [1; 2 + 3]", .type = "list<u8>" },
    // Within one statement a number stays open.
    { .source = "let double (n: bigint) = n * 2\nlet x = 5 |> double", .type = "bigint" },
    { .source = "let x = checkedAdd (u8 1) 2", .type = "option<u8>" },
    { .source = "let total xs = sum xs", .type = "list<i64> -> i64" },
    // Comparison and logic
    { .source = "let same a b = a == b", .type = "'a -> 'a -> bool with 'a: comparable" },
    { .source = "let less a b = a < b", .type = "'a -> 'a -> bool with 'a: ordered" },
    { .source = "let f a b = a < b && a == b", .type = "'a -> 'a -> bool with 'a: ordered" },
    { .source = "let f (a: 'x) (b: 'x) = a != b", .type = "'a -> 'a -> bool with 'a: comparable" },
    { .source = "let f a b = [a] == b", .type = "'a -> list<'a> -> bool with 'a: comparable" },
    { .source = "let same a b = a == b\nlet twice a = same (a, a) (a, a)",
      .type = "'a -> bool with 'a: comparable" },
    { .source = "let b = 5MB < 6GB", .type = "bool" },
    { .source = "let f a b = !a || b", .type = "bool -> bool -> bool" },
    // Functions
    { .source = "let id x = x", .type = "'a -> 'a" },
    { .source = "let id (x: 'a): 'a = x", .type = "'a -> 'a" },
    { .source = "let id = fun x -> x", .type = "'a -> 'a" },
    { .source = "let k x _ = x", .type = "'a -> 'b -> 'a" },
    { .source = "let f (a, b) = (b, a)", .type = "('a, 'b) -> ('b, 'a)" },
    { .source = "let f () = 1", .type = "unit -> i64" },
    { .source = "let compose f g x = g (f x)", .type = "('a -> 'b) -> ('b -> 'c) -> 'a -> 'c" },
    { .source = "let compose f g = f >> g", .type = "('a -> 'b) -> ('b -> 'c) -> 'a -> 'c" },
    { .source = "let after f g = f << g", .type = "('a -> 'b) -> ('c -> 'a) -> 'c -> 'b" },
    { .source = "let add5 = (fun x y -> x + y) 5", .type = "i64 -> i64" },
    { .source = "let inc = (_ + 1)", .type = "i64 -> i64" },
    { .source = "let add x y = x + y\nlet inc = add 1", .type = "i64 -> i64" },
    { .source = "let id x = x\nlet p = (id 1, id \"a\")", .type = "(i64, str)" },
    { .source = "let f x = (let id y = y in (id 1, id x))", .type = "'a -> (i64, 'a)" },
    { .source = "let f x =\n    let pair y = (x, y)\n    (pair 1, pair \"a\")",
      .type = "'a -> (('a, i64), ('a, str))" },
    { .source = "let f (g: i64 -> str) = g 1", .type = "(i64 -> str) -> str" },
    { .source = "let f (x: i64 where self > 0) = x", .type = "i64 -> i64" },
    // Conditions are not looked at yet: their integers have rules of their own.
    { .source = "let f (n: u8) xs\n    requires n <= length xs\n    requires n < 99999999999999999999\n"
                "    ensures result > 1.5\n    decreases (n, xs)\n    = [n] @ xs",
      .type = "u8 -> list<u8> -> list<u8>" },
    { .source = "let f (n: u8 where self < 99999999999999999999) = n", .type = "u8 -> u8" },
    { .source = "let f (n: u8) (m: i64) =\n    assert n < m\n    assume n < m because \"it is\"\n    n",
      .type = "u8 -> i64 -> u8" },
    { .source = "let f (n: u8) (m: i64) =\n    while m > 0 do\n        invariant n < m\n        ()",
      .type = "u8 -> i64 -> unit" },
    { .source = "let f (n: i64)\n    requires n > 0\n    ensures result > n\n    = n + 1",
      .type = "i64 -> i64" },
    { .source = "let first x ...rest = x", .type = "'a -> list<'b> -> 'a" },
    { .source = "let others x ...rest = rest\nlet xs = others \"a\" 1 2", .type = "list<i64>" },
    { .source = "let others x ...rest = rest\nlet xs: list<i64> = others \"a\"", .type = "list<i64>" },
    { .source = "let joined (a: str) (b: str) ...words = join a words\nlet f = joined \",\"",
      .type = "str -> list<str> -> str" },
    { .source = "let f x =\n    let g () = x\n    g", .type = "'a -> unit -> 'a" },
    { .source = "let f x =\n    let g y = x + y\n    g 1.5", .type = "f64 -> f64" },
    // Recursion
    { .source = "let rec fact n = if n <= 1 then 1 else n * fact (n - 1)", .type = "i64 -> i64" },
    { .source = "let rec loop x = loop x", .type = "'a -> 'b" },
    { .source = "let rec isEven n = if n == 0 then true else isOdd (n - 1)\n"
                "and isOdd n = if n == 0 then false else isEven (n - 1)",
      .type = "i64 -> bool" },
    { .source = "let rec f (x: 'a): 'a = g x\nand g (x: 'a): 'a = f x", .type = "'a -> 'a" },
    { .source = "let rec f x = g x\nand g y = f y", .type = "'a -> 'b" },
    // A number in a cell is settled at the end of the statement, too.
    { .source = "let r = ref []\nr <- [1]\nlet f () = r.value", .type = "unit -> list<i64>" },
    // A type variable can be named in any part of a definition.
    { .source = "let f x =\n    ignore ((fun (y: 'b) -> y) x)\n    x", .type = "'a -> 'a" },
    { .source = "let f () =\n"
                "    let g (x: 'a) = x == x\n"
                "    let h (x: 'a) = x\n"
                "    (g 1, h (fun y -> y + 1))",
      .type = "unit -> (bool, i64 -> i64)" },
    { .source = "let f (x: 'a) = x\nlet g (x: 'a) (y: 'a) = 1", .type = "'a -> 'a -> i64" },
    // Tuples, lists and strings
    { .source = "let p = (1, \"a\", 2.5)", .type = "(i64, str, f64)" },
    { .source = "let (a, b) = (1, \"a\")", .type = "str" },
    { .source = "let xs = [Some 1; None]", .type = "list<option<i64>>" },
    { .source = "let xs = []", .type = "list<'a>" },
    { .source = "let xs = 1 :: 2 :: []", .type = "list<i64>" },
    { .source = "let xs = [1] @ [2]", .type = "list<i64>" },
    { .source = "let xs = [1..5]", .type = "list<i64>" },
    { .source = "let xs: list<u8> = [1..2..9]", .type = "list<u8>" },
    { .source = "let xs = ['a'..'e']", .type = "list<str>" },
    { .source = "let f xs i = xs[i]", .type = "list<'a> -> i64 -> 'a" },
    { .source = "let f x = $\"{x} and {1}\"", .type = "'a -> str" },
    { .source = "let r: result<i64, str> = Error \"no\"", .type = "result<i64, str>" },
    // Pipes
    { .source = "let xs = [1; 2] |> map (fun x -> f64 x)", .type = "list<f64>" },
    { .source = "let n = [\"a\"] |> map byte_length |> sum", .type = "i64" },
    { .source = "let xs = [0.5] |> filter (_ > 0.1)", .type = "list<f64>" },
    // Control flow
    { .source = "let f c = if c then 1 else 2", .type = "bool -> i64" },
    { .source = "let f c (x: u8) = if c then 1 elif !c then 2 else x", .type = "bool -> u8 -> u8" },
    { .source = "let f c = if c then unreachable else \"a\"", .type = "bool -> str" },
    { .source = "let f n =\n    let mut i = 0\n    while i < n do\n        i <- i + 1\n    i",
      .type = "i64 -> i64" },
    { .source = "let f xs =\n    for x in xs do\n        println (x + 0.5)", .type = "list<f64> -> unit" },
    { .source = "let f () =\n    exit 1\n    2", .type = "unit -> i64" },
    { .source = "let f (xs: seq<u8>) y =\n    for x in xs do\n        println (x + y)",
      .type = "seq<u8> -> u8 -> unit" },
    // `ref` and mutable values
    { .source = "let mk x = ref x", .type = "'a -> ref<'a> with 'a: functionFree" },
    { .source = "let set r v = r <- v", .type = "ref<'a> -> 'a -> unit" },
    { .source = "let get (r: ref<'a>) = r.value", .type = "ref<'a> -> 'a" },
    { .source = "let r = ref []\nr <- [1]\nlet xs = r.value", .type = "list<i64>" },
    { .source = "let r = ref 1\nr.value <- 2\nlet x = r.value", .type = "i64" },
    { .source = "module M =\n    let one = 1\n    let two = one + one", .type = "i64" },
});

/// A source and a part of what is reported for it.
struct ErrorSample
{
    std::string_view source;
    std::string_view message;
};

constexpr auto ErrorSamples = std::to_array<ErrorSample>({
    // Numbers
    { .source = "let x: u8 = 300", .message = "1:13 300 does not fit in u8" },
    { .source = "let x: u8 = -1", .message = "-1 does not fit in u8" },
    { .source = "let x = 9223372036854775808", .message = "does not fit in i64" },
    { .source = "let x = 1e999", .message = "does not fit in f64" },
    { .source = "let x = 99999999999TB", .message = "does not fit in Size" },
    { .source = "let x: int = 1", .message = "write i64" },
    { .source = "let y: float = 1.0", .message = "write f64" },
    { .source = "let y: f64 = 1", .message = "1:14 expected f64, got i64 -> write 1.0" },
    { .source = "let y: i64 = 1.5", .message = "expected i64, got f64" },
    { .source = "let x = 5\nlet f (b: u8) = b\nlet y = f x", .message = "3:11 expected u8, got i64" },
    { .source = "let f () =\n    let x = 5\n    let y: u8 = x\n    y",
      .message = "3:17 expected u8, got i64" },
    { .source = "let x = 1 + 1.0", .message = "convert one side" },
    { .source = "let f (n: i64) (x: f64) = n * x", .message = "convert one side" },
    { .source = R"(let x = "=" * 40)", .message = R"(use repeat 40 "=")" },
    { .source = R"(let f s n = s + "" + repeat 2 "a" - n)", .message = "'-' needs numbers, got str" },
    { .source = "let x = true + 1", .message = "1:9 '+' needs numbers, got bool" },
    { .source = "let x = \"a\" + 1", .message = "1:15 expected str, got i64 -> convert it with 'toText'" },
    { .source = "let f (x: 'a) = x + 1", .message = "a number is needed here, but 'a can be any type" },
    { .source = "let f (x: 'a) = checkedAdd x x",
      .message = "a number is needed here, but 'a can be any type" },
    { .source = "let f (xs: list<'a>) = sum xs",
      .message = "-> write a number type in its place, as in (x: i64)" },
    { .source = "let x = str 1",
      .message = "'str' is a type, not a function -> convert a value with 'toText'" },
    { .source = "let xs = [0.5..1.5]", .message = "expected" },
    { .source = "let xs = ['a'..'b'..'c']", .message = "expected i64, got str" },
    { .source = "let xs = [1..true..5]", .message = "1:14 expected i64, got bool" },
    { .source = "let xs = [1..\"a\"]", .message = "1:14 expected i64, got str" },
    { .source = "let x = u8 \"1\"", .message = "1:12 expected a number, got str" },
    { .source = "let x: u8 = -1", .message = "-> write a type that has negative numbers, as in (x: i64)" },
    { .source = "let x: i8 = -129",
      .message = "-> write a number closer to 0, or a type that is large enough" },
    { .source = "let f (a: u8) (b: i64) = a + b", .message = "convert one side, as in 'i64 n'" },
    { .source = "let f (a: i64) (b: bigint) = a + b", .message = "convert one side, as in 'bigint n'" },
    { .source = "let f (a: f32) (b: f64) = a + b", .message = "convert one side, as in 'f64 n'" },
    // Functions
    { .source = "let f x = x x", .message = "would contain itself" },
    { .source = "let f (x: i64) = x\nlet y = f 1 2", .message = "2:13 this argument is too much" },
    { .source = "let y = 1 2", .message = "this is no function" },
    { .source = "let f () = 1\nf", .message = "2:1 this function is not called -> write 'f ()' to call it" },
    { .source = "module M =\n    let f () = 1\nM.f", .message = "3:1 this function is not called" },
    { .source = "let f (g: 'a -> 'a) = g 1", .message = "1:25 expected 'a, got i64" },
    { .source = "let f (x: 'a): 'a = 1", .message = "expected 'a, got i64" },
    { .source = "let f (x: 'a) (y: 'b): 'a = y", .message = "expected 'a, got 'b" },
    { .source = "let f (x: 'a) = (let g y = [x; y; 1] in g)", .message = "expected 'a, got i64" },
    { .source = "println (fun (x: 'a) -> x)", .message = "add a type annotation" },
    { .source = "let f (x: i64): str = x", .message = "expected str, got i64" },
    { .source = "let xs = [1] |> map toUpper", .message = "expected" },
    { .source = "let s = 5 |> toUpper", .message = "1:9 expected str, got i64" },
    { .source = "let f (x: list<i64, str>) = x", .message = "'list' needs 1 type argument, but 2 are given" },
    { .source = "let f (x: str<i64>) = x", .message = "'str' needs no type arguments, but 1 is given" },
    // Limits
    { .source = "let same a b = a == b\nlet x = same same same", .message = "cannot be compared" },
    { .source = "let mk x = ref x\nlet r = mk (fun y -> y + 1)", .message = "cannot hold a function" },
    { .source = "let r = ref (fun x -> x + 1)", .message = "cannot hold a function" },
    { .source = "let mut f = fun x -> x + 1", .message = "cannot hold a function" },
    { .source = "let mut xs = []\nxs <- [fun x -> x + 1]", .message = "a 'let mut' at the top level" },
    { .source = "let b = ref 1 == ref 1", .message = "values of the type ref<i64> cannot be compared" },
    { .source = "let b = true < false", .message = "values of the type bool cannot be compared" },
    { .source = "let b = [1] < [2]", .message = "values of the type list<i64> cannot be compared" },
    { .source = "let f (a: FileHandle) (b: FileHandle) = a == b", .message = "cannot be compared" },
    // Control flow
    { .source = "let x = if 1 then 2 else 3", .message = "1:12 expected bool, got i64" },
    { .source = "let f c = if c then 1 else \"a\"",
      .message = "1:28 the branches have different types: i64 and str" },
    { .source = "let f c: i64 = if c then 1 else \"a\"", .message = "1:33 expected i64, got str" },
    { .source = "let f c = if c then 1", .message = "expected unit, got i64" },
    { .source = "if 1 then ()", .message = "1:4 expected bool, got i64" },
    { .source = "while true do\n    1", .message = "2:5 expected unit, got i64" },
    { .source = "for x in [1] do\n    x", .message = "2:5 expected unit, got i64" },
    { .source = "while 1 do\n    println 1", .message = "expected bool, got i64" },
    { .source = "for x in 5 do\n    println x", .message = "expected list<'a>, got i64" },
    // `ref` and mutable values
    { .source = "let r = ref []\nr <- [1]\nlet xs: list<str> = r.value",
      .message = "3:21 expected list<str>, got list<i64>" },
    { .source = "let x = 1\nx <- 2", .message = "2:1 this cannot be changed" },
    { .source = "let mut x = 1\nx <- \"a\"", .message = "2:6 expected i64, got str" },
    // Open types
    { .source = "println []",
      .message = "1:9 the type of this is not known, only that it is list<'a> -> add a "
                 "type annotation" },
    { .source = "let r = ref []", .message = "add a type annotation" },
    { .source = "let r: ref<list<'a>> = ref []", .message = "only functions and literals can have" },
    { .source = "let f () = ignore None", .message = "add a type annotation" },
    { .source = "let (a, b) = (1, 2, 3)", .message = "expected (i64, i64, i64), got ('a, 'b)" },
});

/// Sources with something that is not handled yet, one for each row of the list and each other use.
constexpr auto NotSupportedSources = std::to_array<std::string_view>({
    "let xs = [for x in [1] -> x]",
    "let f x =\n    match x with\n    | _ -> 1",
    "let f (r: result<i64, str>) = try r with | Error _ -> 0",
    "let f x = lazy x",
    "let f x = seq { yield x }",
    "let f () = (& git log)",
    "let f (x: option<Error>) = x?.code",
    "let f x = Ok (x?)",
    "let f x = x ?| 1",
    "let f (Some x) = x",
    "let f [x] = x",
    "let f (x :: y) = x",
    "let f (x as y) = x",
});

} // namespace

TEST_CASE("Inference: the type of a definition")
{
    auto const sample = GENERATE(from_range(TypeSamples));
    CAPTURE(sample.source);
    CHECK(lastType(sample.source) == sample.type);
}

TEST_CASE("Inference: errors")
{
    auto const sample = GENERATE(from_range(ErrorSamples));
    CAPTURE(sample.source);
    auto const messages = typeErrorsIn(sample.source);
    CHECK_THAT(messages, ContainsSubstring(std::string { sample.message }));
    CHECK(std::ranges::count(messages, '\n') == 1);
}

TEST_CASE("Inference: what is not supported yet is reported")
{
    auto const source = GENERATE(from_range(NotSupportedSources));
    CAPTURE(source);
    CHECK_THAT(typeErrorsIn(source), ContainsSubstring("not supported yet: "));
}

TEST_CASE("Inference: a correct program has no errors")
{
    // Until everything is supported: no errors but that something is not.
    constexpr auto NotSupportedYet = std::string_view { "not supported yet" };
    auto complete = std::size_t { 0 };
    for (auto const& program: syntax::testing::corpus(ENDO_STRICT_TESTS_DIR))
    {
        auto const hasError =
            program.source.contains("# expect-error:") || program.source.contains("# expect-parse-error:");
        auto const hasImport = program.source.contains("\nimport ");
        if (hasError || hasImport)
            continue;
        CAPTURE(program.name);
        auto const result = inferred(program.source);
        auto others = result.diagnostics | std::views::filter([&](Diagnostic const& diagnostic) {
                          return !diagnostic.message.starts_with(NotSupportedYet);
                      })
                      | std::ranges::to<std::vector>();
        CHECK(testing::messages(others).empty());
        complete += result.diagnostics.empty() ? 1 : 0;
    }
    CAPTURE(complete);
    CHECK(complete > 170);
}

TEST_CASE("Inference: the mistakes in the corpus are found")
{
    constexpr auto Programs = std::to_array<std::string_view>({
        "errors/ambiguous_field.endo",
        "errors/compare_functions.endo",
        "errors/copied_datetime.endo",
        "errors/datetime_by_hand.endo",
        "errors/generic_integer.endo",
        "errors/generic_number.endo",
        "errors/mixed_number_types.endo",
        "errors/ref_holding_function.endo",
        "errors/u8_out_of_range.endo",
        "errors/wrong_argument_type.endo",
    });
    auto found = std::size_t { 0 };
    for (auto const& program: syntax::testing::corpus(ENDO_STRICT_TESTS_DIR))
    {
        if (!std::ranges::contains(Programs, program.name))
            continue;
        CAPTURE(program.name);
        ++found;
        auto const messages = typeErrorsIn(program.source);
        CHECK(std::ranges::count(messages, '\n') == 1);
        for (auto const& expected: syntax::testing::valuesOf(program, "# expect-error:"))
            CHECK_THAT(messages, ContainsSubstring(expected));
    }
    CHECK(found == Programs.size());
}

TEST_CASE("Inference: an error causes no others")
{
    CHECK(typeErrorsIn("let f (x: i64): str = x\nlet y = f \"a\"\nlet z = f 1 + \"a\"")
          == "1:23 expected str, got i64 -> convert it with 'toText'\n2:11 expected i64, got str\n");
    CHECK(typeErrorsIn("let x = 1 + 1.0\nlet y = x + 1\nlet z: str = x\nprintln [x]")
          == "1:9 the two sides have different types: i64 and f64 -> convert one side: write 1.0\n");
    // What the branches give has any type then.
    CHECK(typeErrorsIn("let f c =\n    let x = if c then \"a\" else 1\n    (x + 1, x + \"b\")")
          == "2:32 the branches have different types: str and i64\n");
    // One annotation makes both types known.
    CHECK_THAT(typeErrorsIn("let f x y = (x, y)\nlet g = f []"), ContainsSubstring("2:11 the type of this"));
    CHECK(std::ranges::count(typeErrorsIn("let f x y = (x, y)\nlet g = f []"), '\n') == 1);
    CHECK(std::ranges::count(typeErrorsIn("let a = ref []\nlet b = ref []"), '\n') == 2);
    // The 'a of a statement is not that of a later definition.
    CHECK(
        std::ranges::count(typeErrorsIn("println (fun (x: 'a) -> x)\nlet g (z: 'a) = z\nprintln (g 1)"), '\n')
        == 1);
    CHECK(std::ranges::count(
              typeErrorsIn("println (fun (x: 'a) -> x == x)\nlet g (z: 'a) = z\nignore (g (fun y -> y + 1))"),
              '\n')
          == 1);
    // What is expected of a call tells what its arguments are.
    CHECK(typeErrorsIn("let id x = x\nlet y: str = id 5")
          == "2:17 expected str, got i64 -> convert it with 'toText'\n");
}

TEST_CASE("Inference: every expression and pattern has a type")
{
    auto const result = inferred("let pair a (b, _) = (a, [b + 1])\n"
                                 "let r = ref []\n"
                                 "r <- [pair \"x\" (1, 2)]\n"
                                 "for (name, xs) in r.value do\n"
                                 "    println $\"{name}: {xs |> map (_ * 2)}\"\n"
                                 "let last = if true then Some (fun x -> x + 1) else None\n");
    CHECK(testing::messages(result.diagnostics).empty());
    auto missing = std::string {};
    auto const visit = [&](this auto const& self, auto const& node) -> void {
        using Node = std::remove_cvref_t<decltype(node)>;
        if constexpr (std::is_same_v<Node, syntax::Expr> || std::is_same_v<Node, syntax::Pattern>)
            if (!result.file.typeOf.contains(node.id))
                missing += std::format("{}:{} ", node.range.line, node.range.column);
        syntax::forEachChild(node, self);
    };
    for (auto const& statement: result.file.resolved.file.statements)
        visit(*statement);
    CHECK(missing.empty());
}

TEST_CASE("Inference: each use of something generic has its type arguments")
{
    // In the function outer, its own variable has the number 0, and that of inner the number 1.
    auto const result = inferred("let id x = x\n"
                                 "let outer a =\n"
                                 "    let inner b = (a, b)\n"
                                 "    (inner 1, inner (id a))\n"
                                 "let e = []\n"
                                 "let xs = [1] @ e\n"
                                 "let rec count xs = count xs\n");
    CHECK(testing::messages(result.diagnostics).empty());
    auto uses = std::vector<std::string> {};
    for (auto const& [node, arguments]: result.file.typeArguments)
    {
        auto text = std::format("{}:", std::to_underlying(node));
        for (auto const argument: arguments)
            text += " " + toString(Scheme { .types = result.file.types, .type = argument, .variables = {} });
        uses.push_back(text.substr(text.find(' ') + 1));
    }
    std::ranges::sort(uses);
    CHECK(uses == std::vector<std::string> { "'a", "'a", "'a 'b", "i64", "i64" });
    auto numbers = std::vector<std::vector<uint32_t>> {};
    for (auto const& [node, generics]: result.file.generics)
        numbers.push_back(generics.variables);
    std::ranges::sort(numbers);
    CHECK(numbers == std::vector<std::vector<uint32_t>> { { 0 }, { 0 }, { 0 }, { 0, 1 }, { 1 } });
}

TEST_CASE("Inference: a type that grows without bound is an error")
{
    auto source = std::string { "let p1 x = (x, x)\n" };
    for (auto const index: std::views::iota(2, 40))
        source += std::format("let p{} x = p{} (p{} x)\n", index, index - 1, index - 1);
    CHECK(typeErrorsIn(source)
          == "5:5 the type of this is too large -> write a type with a name of its own for its parts\n");

    source = "let double x = (x, x)\nprintln (";
    constexpr auto Uses = 100;
    for ([[maybe_unused]] auto const index: std::views::iota(0, Uses))
        source += "double (";
    source += "1" + std::string(Uses, ')') + ")";
    CHECK_THAT(typeErrorsIn(source), ContainsSubstring("the type of this is too large"));

    source = "let f a0 =\n";
    for (auto const index: std::views::iota(1, 3000))
        source += std::format("    let a{} = [a{}]\n", index, index - 1);
    source += "    1\n";
    CHECK_THAT(typeErrorsIn(source), ContainsSubstring("the type of this is too large"));
}

TEST_CASE("Inference: many arguments, elements and operators")
{
    constexpr auto Count = 20'000;
    auto call = std::string { "let f x = x" };
    auto list = std::string { "let xs = [1" };
    for ([[maybe_unused]] auto const index: std::views::iota(0, Count))
    {
        call += " 1";
        list += "; 1";
    }
    CHECK(lastType(list + "]") == "list<i64>");
    CHECK_THAT(typeErrorsIn(call), ContainsSubstring("the type of this is too large"));
}

TEST_CASE("Inference: the deepest expressions")
{
    // A tree has at most 256 levels; the parser reports deeper ones.
    constexpr auto Levels = 240;
    auto const nested = [](std::string_view open, std::string_view inner, std::string_view close) {
        auto text = std::string { "let x = " };
        for ([[maybe_unused]] auto const level: std::views::iota(0, Levels / 2))
            text += open;
        text += inner;
        for ([[maybe_unused]] auto const level: std::views::iota(0, Levels / 2))
            text += close;
        return text;
    };
    CHECK(lastType(nested("(", "1", ")")) == "i64");
    CHECK(lastType(nested("1 + (", "1", ")")) == "i64");
    CHECK(lastType(nested("(if true then 1 else ", "1", ")")) == "i64");
    CHECK_THAT(lastType(nested("(fun y -> ", "1", ")")), ContainsSubstring("'a -> 'b -> "));
}

TEST_CASE("Inference: the time grows with the size of the file")
{
    auto const program = [](int count) {
        auto source = std::string { "let id0 x = x\nlet state = ref []\n" };
        for (auto const index: std::views::iota(1, count))
            source += std::format("let id{0} x = id{1} x\n"
                                  "let sum{0} (a: u8) b =\n"
                                  "    let mut c = a + b\n"
                                  "    while c < 9 do\n"
                                  "        c <- c + 1\n"
                                  "    let pair y = (y, id{0} c)\n"
                                  "    [pair 1; pair 2] |> map (fun (p, q) -> $\"{{p}} {{q}}\")\n"
                                  "state <- sum{0} 1 2\n",
                                  index,
                                  index - 1);
        return source;
    };
    auto const timeFor = [&](int count) {
        auto const source = program(count);
        return testing::timeOf([&] {
            auto const result = inferred(source);
            CHECK(result.diagnostics.empty());
            CHECK_FALSE(result.file.exports.empty());
        });
    };
    constexpr auto Count = 500;
    constexpr auto Factor = 4;
    auto const small = timeFor(Count);
    auto const large = timeFor(Count * Factor);
    CAPTURE(small, large);
    // Linear would be 4 times as long, quadratic 16 times.
    CHECK(large < small * Factor * 2.5);
}
