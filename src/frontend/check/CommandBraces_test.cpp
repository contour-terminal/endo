// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <format>
#include <ranges>
#include <string>
#include <string_view>

#include <frontend/check/CommandBraces.hpp>

using namespace endo::frontend;

namespace
{

/// @return The words with a space between them, or what is wrong and where.
[[nodiscard]] std::string expanded(std::string_view text)
{
    auto const words = expandBraces(text);
    if (!words)
        return words.error().mistake == BraceMistake::TooManyWords
                   ? "too many"
                   : std::format("wrong at {}, {} long", words.error().offset, words.error().length);
    auto all = std::string {};
    for (auto const& word: *words)
    {
        auto const whole = word | std::views::join | std::ranges::to<std::string>();
        all += (all.empty() ? "" : " ") + (whole.empty() ? "-" : whole);
    }
    return all;
}

struct Row
{
    std::string_view text;
    std::string_view words;
};

} // namespace

TEST_CASE("CommandBraces: alternatives and ranges")
{
    auto const rows = std::to_array<Row>({
        { .text = "{a,b}", .words = "a b" },
        { .text = "{,b,}", .words = "- b -" },
        { .text = "{a,{b,c}d}", .words = "a bd cd" },
        { .text = "{{a,b}{1,2},c}", .words = "a1 a2 b1 b2 c" },
        { .text = "{a,{b}}", .words = "a {b}" },
        { .text = "{a..b,c}", .words = "a..b c" },
        { .text = "{x,{1..3}}", .words = "x 1 2 3" },
        { .text = "{1..3}", .words = "1 2 3" },
        { .text = "{3..1}", .words = "3 2 1" },
        { .text = "{-1..1}", .words = "-1 0 1" },
        { .text = "{7..7}", .words = "7" },
        { .text = "{a..e}", .words = "a b c d e" },
        { .text = "{c..a}", .words = "c b a" },
        // Zeros in front give all numbers the same width, as in a shell.
        { .text = "{08..10}", .words = "08 09 10" },
        { .text = "{9223372036854775806..9223372036854775807}",
          .words = "9223372036854775806 9223372036854775807" },
        // What is wrong.
        { .text = "{1..a}", .words = "wrong at 0, 6 long" },
        { .text = "{1..}", .words = "wrong at 0, 5 long" },
        { .text = "{1..5..2}", .words = "wrong at 0, 9 long" },
        { .text = "{ab..c}", .words = "wrong at 0, 7 long" },
        { .text = "{1..9223372036854775808}", .words = "wrong at 0, 24 long" },
        { .text = "{x,{1..{2,3}}}", .words = "wrong at 3, 10 long" },
        { .text = "{1..10001}", .words = "too many" },
        { .text = "{0,{1..10000}}", .words = "too many" },
        { .text = "{{1..101}{1..100},a}", .words = "too many" },
        { .text = "{-9223372036854775808..9223372036854775807}", .words = "too many" },
    });
    for (auto const& row: rows)
    {
        CAPTURE(row.text);
        CHECK(expanded(row.text) == row.words);
    }
    CHECK(expandBraces("{1..10000}")->size() == MostWords);
}

TEST_CASE("CommandBraces: the pieces of a word")
{
    auto const words = expandBraces("{a*{*,}*b,**}");
    REQUIRE(words);
    CHECK(*words == std::vector<PiecedWord> { { "a*", "*", "*b" }, { "a*", "*b" }, { "**" } });
}

TEST_CASE("CommandBraces: many braces in each other")
{
    auto const depth = std::size_t { 5000 };
    auto nested = std::string {};
    while (nested.size() < 3 * depth)
        nested += "{b,";
    nested += "a" + std::string(depth, '}');
    CHECK(expandBraces(nested)->size() == depth + 1);
}
