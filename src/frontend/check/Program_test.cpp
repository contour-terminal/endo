// SPDX-License-Identifier: Apache-2.0
#include <core/platform/testing/InMemoryFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>

#include <frontend/check/TestProgram.hpp>

using namespace endo::frontend;
using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::Equals;

namespace
{

/// @return How often a part occurs in a text.
[[nodiscard]] std::size_t occurrences(std::string_view text, std::string_view part)
{
    auto count = std::size_t { 0 };
    for (auto at = text.find(part); at != std::string_view::npos; at = text.find(part, at + part.size()))
        ++count;
    return count;
}

/// Declarations of a type `U` with a mistake, one for each way in which a type can be wrong.
constexpr auto WrongTypes = std::array<std::string_view, 24> {
    // A type that is not known
    "type U =\n    | One of Missing\n    | Two",
    "type U =\n    | One of (i64, Missing)\n    | Two",
    "type U =\n    | One of list<Missing>\n    | Two",
    "type U =\n    | One of (Missing -> i64)\n    | Two",
    "type U = { one: Missing; two: i64 }",
    "type U = Missing where self > 0",
    // Wrong type arguments
    "type U =\n    | One of list<i64, i64>\n    | Two",
    "type U =\n    | One of U<i64>\n    | Two",
    "type U =\n    | One of 'b\n    | Two",
    "type U<'a, 'a> =\n    | One of 'a\n    | Two",
    "type U<'n: Missing> =\n    | One of i64\n    | Two",
    "type U<'n: Missing> = { one: i64 }",
    "type U =\n    | One of ref<(i64 -> i64)>\n    | Two",
    // Names that are there twice
    "type U =\n    | One of i64\n    | One\n    | Two",
    "type U =\n    | One\n    | One of (i64, i64)\n    | Two",
    "type U = { one: i64; one: str }",
    "type U<'a> =\n    | One of 'a\n    | Two\ntype U =\n    | One",
    "type U =\n    | One\n    | Two\ntype U<'a> = { one: 'a }",
    "type U = { one: i64 }\ntype U<'n: i64> = i64 where self > 0",
    // Types that are made of themselves
    "type U = U where true",
    "type U = V where true\ntype V = U where true",
    "type V = V where true\ntype U =\n    | One of V\n    | Two",
    // What cannot be read
    "type U =\n    | One of\n    | Two",
    "type U = { one: }",
};

/// Uses of the type `U` of a module `A`, in all places where what it is made of matters.
constexpr auto UsesOfType = std::array<std::string_view, 16> {
    "let f (x: A.U): i64 =\n    match x with\n    | A.One y -> 1\n    | _ -> 2",
    "let f (x: A.U): i64 =\n    match x with\n    | A.One (y, z) -> 1\n    | _ -> 2",
    "let f x =\n    match x with\n    | A.One -> 1\n    | A.Two -> 2",
    "let f (x: A.U<i64>) =\n    match x with\n    | A.One y -> y\n    | A.Two -> 2",
    "let f () = A.One 1",
    "let f () = A.One (1, 2)",
    "let f () = [A.One; A.Two]",
    "let f () = A.U 1",
    "let f () = A.tryU 1",
    "let f (x: A.U) = x.one",
    "let f (x: A.U) = { x with one = 1 }",
    "let f (): A.U = { one = 1 }",
    "let f () = { one = 1 }",
    "let f (x: A.U) (y: A.U) = x == y",
    "let f (x: A.U) (y: A.U) = x < y",
    "let f (x: A.U<3>): i64 = x + 1",
};

/// @param declaration What the module `A` is.
/// @param use What the program does with it, below `import A`.
/// @return The messages of both.
[[nodiscard]] std::string messagesWith(std::string_view declaration, std::string_view use)
{
    auto files = core::platform::testing::InMemoryFileSystem {};
    REQUIRE(files.writeFile("/A.endo", declaration).has_value());
    auto source = FileModuleSource { files, {} };
    return testing::messagesOf({ .name = "main.endo", .source = std::format("import A\n{}\n", use) },
                               source,
                               testing::CheckedUntil::Rules);
}

/// Programs whose error only the lowering finds, which this test does not run; endo-test does.
constexpr auto FoundByLowering = std::to_array<std::string_view>({
    "builtins/brace_open_range_error.endo",
});

} // namespace

TEST_CASE("Program: every program of the corpus", "[frontend][corpus]")
{
    auto const programs = syntax::testing::corpus(ENDO_STRICT_TESTS_DIR);
    auto files = core::platform::testing::InMemoryFileSystem {};
    for (auto const& program: programs)
        REQUIRE(files.writeFile("/" + program.name, program.source).has_value());
    auto source = FileModuleSource { files, {} };
    auto correct = std::size_t { 0 };
    auto wrong = std::size_t { 0 };
    for (auto const& program: programs)
    {
        CAPTURE(program.name);
        if (!syntax::testing::valuesOf(program, "# expect-parse-error:").empty())
            continue; // Corpus_test.cpp has these.
        if (std::ranges::contains(FoundByLowering, program.name)
            || syntax::testing::isWrongInItsEffects(program))
            continue;
        auto const text = testing::messagesOf(program, source, testing::CheckedUntil::Rules);
        auto expected = syntax::testing::valuesOf(program, "# expect-error:");
        expected.append_range(syntax::testing::valuesOf(program, "# expect-follow-on-error:"));
        if (expected.empty())
        {
            // It has no warnings but those that it is about.
            CAPTURE(text);
            auto const warnings = syntax::testing::valuesOf(program, "# expect-warning:");
            for (auto const line: std::views::split(std::string_view { text }, '\n'))
            {
                auto const message = std::string_view { line };
                CHECK_FALSE(message.starts_with("error: "));
                if (message.starts_with("warning: "))
                    CHECK(std::ranges::any_of(
                        warnings, [&](std::string const& warning) { return message.contains(warning); }));
            }
            CHECK((text.empty() || !warnings.empty()));
            ++correct;
        }
        else
        {
            for (auto const& error: expected)
                CHECK_THAT(text, ContainsSubstring(error));
            CAPTURE(text);
            ++wrong;
            CHECK(occurrences(text, "error: ") == expected.size());
        }
    }
    CHECK(correct > 280);
    CHECK(wrong > 30);
}

TEST_CASE("Program: a file that is reached under two names", "[frontend]")
{
    auto files = core::platform::testing::InMemoryFileSystem {};
    auto const write = [&](std::string_view name, std::string_view text) {
        REQUIRE(files.writeFile(name, text).has_value());
    };
    write("/Tools/Text.endo", "type Line = { text: str }\nlet read (l: Line): str = l.text\n");
    write("/Tools/Make.endo", "import Text\nlet make (s: str): Text.Line = { text = s }\n");
    write("/Text.endo", "type Line = { text: str }\nlet read (l: Line): str = l.text\n");
    auto source = FileModuleSource { files, {} };
    auto const check = [&](std::string text) {
        return testing::messagesOf(
            { .name = "main.endo", .source = std::move(text) }, source, testing::CheckedUntil::Rules);
    };
    // `Text` in Make.endo and `Tools.Text` here are the same file, but `Text` here is another one.
    CHECK_THAT(
        check("import Tools.Make\nimport Tools.Text\nprintln (Tools.Text.read (Tools.Make.make \"a\"))\n"),
        Equals(""));
    CHECK_THAT(check("import Tools.Make\nimport Text\nprintln (Text.read (Tools.Make.make \"a\"))\n"),
               ContainsSubstring("expected Text.Line, got Tools.Text.Line"));
}

TEST_CASE("Program: a type of a module that is wrong in some way", "[frontend]")
{
    for (auto const declaration: WrongTypes)
    {
        auto const own = messagesWith(declaration, "let f () = 1");
        CAPTURE(declaration);
        CHECK_FALSE(own.empty());
        for (auto const use: UsesOfType)
        {
            CAPTURE(use);
            // Not every use fits every type. But the mistake in the module is reported once, and what follows
            // is about the program.
            auto const text = messagesWith(declaration, use);
            CHECK(text.starts_with(own));
            CHECK_FALSE(text.substr(own.size()).contains("A.endo"));
        }
    }
}
