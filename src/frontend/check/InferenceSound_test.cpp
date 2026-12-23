// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <algorithm>
#include <array>
#include <format>
#include <string_view>

#include <frontend/check/TestInference.hpp>

/// What may be generic. Each wrong program here writes a value of one type and reads it as another; a checker
/// that makes too much generic accepts it.
using endo::frontend::testing::lastType;
using endo::frontend::testing::typeErrorsIn;

namespace
{

/// A source and everything that is reported for it.
struct WrongProgram
{
    std::string_view source;
    std::string_view messages;
};

constexpr auto WrongPrograms = std::to_array<WrongProgram>({
    // A call makes a new value, also if the name of the function looks like that of a case.
    { .source = "let Mk x = ref x\n"
                "let r = Mk []\n"
                "r <- [1]\n"
                "let s: list<str> = r.value",
      .messages = "4:20 expected list<str>, got list<i64>\n" },
    { .source = "module M =\n"
                "    let Mk x = ref x\n"
                "let f () =\n"
                "    let r = [M.Mk []]\n"
                "    r[0].value <- [1]\n"
                "    let s: list<ref<list<str>>> = r\n"
                "    s",
      .messages = "6:35 expected list<ref<list<str>>>, got list<ref<list<i64>>>\n" },
    { .source = "let mk x = ref x\nlet r = (mk [])\nr <- [1]\nlet s: list<str> = r.value",
      .messages = "4:20 expected list<str>, got list<i64>\n" },
    // The parts of a literal are looked at.
    { .source = "let p = Some (ref [])\n"
                "let a: option<ref<list<i64>>> = p\n"
                "let b: option<ref<list<str>>> = p",
      .messages = "3:33 expected option<ref<list<str>>>, got option<ref<list<i64>>>\n" },
    { .source = "let p = [ref []]\n"
                "let a: list<ref<list<i64>>> = p\n"
                "let b: list<ref<list<str>>> = p",
      .messages = "3:31 expected list<ref<list<str>>>, got list<ref<list<i64>>>\n" },
    { .source = "let p = (ref [], 1)\n"
                "let a: (ref<list<i64>>, i64) = p\n"
                "let b: (ref<list<str>>, i64) = p",
      .messages = "3:32 expected (ref<list<str>>, i64), got (ref<list<i64>>, i64)\n" },
    // What belongs to a definition further out is not generic: a type that is put into another one, ...
    { .source = "let r = ref None\nlet f x = r <- Some [x]\nf 1\nf \"a\"",
      .messages = "4:3 expected i64, got str\n" },
    // ... one that becomes equal to another one, ...
    { .source = "let f x =\n    let g y = [x; y]\n    (g 1, g \"a\")",
      .messages = "3:13 expected i64, got str\n" },
    { .source = "let f () =\n"
                "    let mut c = []\n"
                "    let put x = c <- [x]\n"
                "    put 1\n"
                "    put \"a\"",
      .messages = "5:9 expected i64, got str\n" },
    // ... and that of a value.
    { .source = "let f () =\n"
                "    let r = ref []\n"
                "    let g () = r\n"
                "    let a: ref<list<i64>> = g ()\n"
                "    let b: ref<list<str>> = g ()\n"
                "    b",
      .messages = "5:29 expected ref<list<str>>, got ref<list<i64>>\n" },
    // All of a `let rec` are functions.
    { .source = "let f () =\n"
                "    let rec mk () = r\n"
                "    and r = ref []\n"
                "    let a = mk ()\n"
                "    a <- [1]\n"
                "    let b: ref<list<str>> = mk ()\n"
                "    b.value",
      .messages = "3:9 'r' is not a function -> define it before the 'let rec'\n" },
    { .source = "let rec mk () = r\nand r = ref []\nmk ()\nlet x: i64 = r",
      .messages = "2:5 'r' is not a function -> define it before the 'let rec'\n" },
    { .source = "let rec r = ref []\nand mk () = r",
      .messages = "1:9 'r' is not a function -> define it before the 'let rec'\n" },
    { .source = "let rec xs = 1 :: xs",
      .messages = "1:9 'xs' is not a function -> define it before the 'let rec'\n" },
});

} // namespace

TEST_CASE("Inference: a wrong program that needs too much to be generic")
{
    auto const program = GENERATE(from_range(WrongPrograms));
    CAPTURE(program.source);
    CHECK(typeErrorsIn(program.source) == program.messages);
}

TEST_CASE("Inference: a type that stays open in a local group is an error, as at the top level")
{
    constexpr auto Local = std::string_view { "let h () =\n"
                                              "    let rec isDone n = length (items n) == 0\n"
                                              "    and items n = if isDone n then [] else items (n - 1)\n"
                                              "    isDone 1" };
    constexpr auto TopLevel = std::string_view { "let rec isDone n = length (items n) == 0\n"
                                                 "and items n = if isDone n then [] else items (n - 1)" };
    constexpr auto Message =
        std::string_view { "the type of this is not known, only that it is list<'a> -> add a "
                           "type annotation, as in (x: list<i64>)\n" };
    CHECK(typeErrorsIn(Local) == std::format("2:31 {}", Message));
    CHECK(typeErrorsIn(TopLevel) == std::format("1:27 {}", Message));
}

TEST_CASE("Inference: a recursive use inside a nested 'let' has type arguments")
{
    using endo::frontend::testing::argumentsIn;
    CHECK(argumentsIn("let rec go x n =\n"
                      "    if n == 0 then [x]\n"
                      "    else\n"
                      "        let rest = go x (n - 1)\n"
                      "        x :: rest")
          == "4:20 'a");
    CHECK(argumentsIn("let rec go x =\n"
                      "    let rec inner y =\n"
                      "        let a = go x\n"
                      "        let b = inner y\n"
                      "        y\n"
                      "    let c = inner 1\n"
                      "    x")
          == "3:17 'a, 4:17 'b, 6:13 i64");
    // Each function of a local group counts its variables on its own.
    CHECK(argumentsIn("let f x =\n"
                      "    let rec one y = other y\n"
                      "    and other y = if true then y else one y\n"
                      "    (x, one 1)")
          == "2:21 'b, 3:39 'c, 4:9 i64");
}

TEST_CASE("Inference: a pattern in a 'let rec' is reported once")
{
    // The parser does so.
    for (auto const* const pattern: { "(f, g)", "_", "()", "[f]", "(Some f)", "(f as g)" })
    {
        for (auto const* const head: { "let rec ", "let rec h x = h x\nand " })
        {
            auto const source = std::format("{}{} = unreachable", head, pattern);
            CAPTURE(source);
            CHECK(std::ranges::count(typeErrorsIn(source), '\n') == 1);
        }
    }
}

TEST_CASE("Inference: cases of unions are literals, and a 'fun' is a function")
{
    CHECK(lastType("let e = Some []") == "option<list<'a>>");
    CHECK(lastType("type Box<'a> = | Wrap of 'a\nlet e = Wrap []") == "Box<list<'a>>");
    CHECK(typeErrorsIn("type Box<'a> = | Wrap of 'a\n"
                       "let b = Wrap (ref [])\n"
                       "let one: Box<ref<list<i64>>> = b\n"
                       "let two: Box<ref<list<str>>> = b")
          == "4:32 expected Box<ref<list<str>>>, got Box<ref<list<i64>>>\n");
    CHECK(lastType("let rec f = fun x -> if true then x else f x") == "'a -> 'a");
    CHECK(lastType("let rec f = (fun x -> g x)\nand g x = f x") == "'a -> 'b");
}
