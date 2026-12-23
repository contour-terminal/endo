// SPDX-License-Identifier: Apache-2.0
#include <core/platform/testing/InMemoryFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <cstddef>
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
        auto const text = testing::messagesOf(program, source, testing::CheckedUntil::Rules);
        auto const expected = syntax::testing::valuesOf(program, "# expect-error:");
        if (expected.empty())
        {
            CHECK_THAT(text, Equals(""));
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
