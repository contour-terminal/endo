// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <array>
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

TEST_CASE("Inference: cases of unions are literals, and a 'fun' is a function")
{
    CHECK(lastType("let e = Some []") == "option<list<'a>>");
    CHECK(lastType("let rec f = fun x -> if true then x else f x") == "'a -> 'a");
    CHECK(lastType("let rec f = (fun x -> g x)\nand g x = f x") == "'a -> 'b");
}
