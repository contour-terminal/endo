// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <ranges>
#include <set>
#include <string_view>
#include <utility>

#include <frontend/prompt/TestPromptLines.hpp>

using namespace endo::frontend::testing;

namespace
{

/// @return Whether an expectation is one of those that the file describes.
[[nodiscard]] bool isKnown(std::string_view expected)
{
    constexpr auto Whole = std::to_array<std::string_view>({ "nothing", "incomplete" });
    constexpr auto Parts = std::to_array<std::string_view>({ "command", "value", "statement" });
    constexpr auto Error = std::string_view { "error: " };
    if (expected.empty())
        return false; // It has no parts, so all of them would be known.
    if (expected.starts_with(Error))
        return expected.size() > Error.size();
    return std::ranges::contains(Whole, expected)
           || std::ranges::all_of(expected | std::views::split(PartDivider), [&](auto const part) {
                  return std::ranges::contains(Parts, std::string_view { part });
              });
}

} // namespace

TEST_CASE("PromptCorpus: the form of the file", "[frontend][prompt][corpus]")
{
    auto const lines = parsePromptLines("# comment\n> ls |\n>>   wc\r\n>>\n=> command\n\n"
                                        "with: let x = 1\n> x # a\n=> value ; error\n>\n");
    REQUIRE(lines.size() == 3);
    CHECK(lines[0].text == "ls |\n  wc\n");
    CHECK(lines[0].expected == "command");
    CHECK(lines[0].scope.empty());
    CHECK(lines[1].text == "x # a");
    CHECK(lines[1].scope == "let x = 1");
    CHECK_FALSE(isKnown(lines[1].expected));
    CHECK(lines[2].text.empty());
    CHECK(lines[2].scope.empty());
    CHECK_FALSE(isKnown(lines[2].expected));
}

TEST_CASE("PromptCorpus: every line is there once and has an expectation", "[frontend][prompt][corpus]")
{
    auto const lines = readPromptLines(ENDO_PROMPT_LINES);
    CHECK(lines.size() > 400);
    auto seen = std::set<std::pair<std::string_view, std::string_view>> {};
    for (auto const& line: lines)
    {
        CAPTURE(line.scope, line.text, line.expected);
        CHECK(isKnown(line.expected));
        CHECK(seen.emplace(line.scope, line.text).second);
    }
}
