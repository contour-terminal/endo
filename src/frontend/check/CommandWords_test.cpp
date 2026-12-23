// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <format>
#include <ranges>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <frontend/check/CommandWords.hpp>
#include <frontend/syntax/CommandWord.hpp>
#include <frontend/syntax/Parser.hpp>

using namespace endo::frontend;

namespace
{

struct Row
{
    std::string_view text;
    std::string_view words;
};

/// @return The arguments of a bare word: a text in <…>, a pattern in *…*, and the number of a computed part.
[[nodiscard]] std::string wordsOf(std::string_view text)
{
    auto const range = SourceRange { .line = 1, .column = 1, .endLine = 1, .endColumn = 1 };
    auto const word =
        syntax::CommandArgument { .kind = syntax::ArgumentKind::Word,
                                  .range = range,
                                  .parts = syntax::splitWord(text, range, syntax::WordPosition::Start),
                                  .value = nullptr };
    auto const words = expandWord(word);
    if (!words)
        return "wrong";
    auto all = std::string {};
    for (auto const& each: words->words)
    {
        auto parts = std::string {};
        for (auto const& fragment: each.fragments)
        {
            if (auto const* const written = std::get_if<std::string>(&fragment))
                parts += *written;
            else
                parts += std::format("${}", std::get<std::size_t>(fragment));
        }
        auto const isPattern = each.use == ArgumentUse::Pattern;
        all += std::format("{}{}{}", isPattern ? "*" : "<", parts, isPattern ? "*" : ">");
    }
    return all;
}

/// @return The arguments that a word in a source stands for.
/// @param value What each computed part of it has as its value.
[[nodiscard]] std::vector<std::string> patternsOf(std::string_view word, std::string_view value)
{
    auto diagnostics = Diagnostics { "t.endo" };
    auto const file = syntax::parse(std::format("& git {}", word), "t.endo", diagnostics);
    REQUIRE(!diagnostics.hasErrors());
    auto const& statement = std::get<syntax::ExprStmt>(file.statements.front()->node);
    auto const& command = std::get<syntax::CommandExpr>(statement.expr->node);
    auto const words = expandWord(std::get<syntax::ProgramStage>(command.stages.front()).arguments.front());
    REQUIRE(words);
    auto all = std::vector<std::string> {};
    for (auto const& each: words->words)
    {
        auto& text = all.emplace_back();
        for (auto const& fragment: each.fragments)
        {
            auto const* const written = std::get_if<std::string>(&fragment);
            text += written != nullptr ? std::string_view { *written } : value;
        }
    }
    return all;
}

/// @return Whether a pattern looks into folders in folders.
[[nodiscard]] bool isRecursive(std::string_view pattern)
{
    return std::ranges::any_of(pattern | std::views::split('/'),
                               [](auto const& part) { return std::string_view { part } == "**"; });
}

} // namespace

TEST_CASE("CommandWords: only '**' in one piece is recursive")
{
    auto const values = std::to_array<std::string_view>({ "", "/", "a/", "/a", "a", "/a/", "a/b" });
    auto const plain = std::to_array<std::string_view>({
        // Known before the program runs.
        R"(*""*)",
        "*{,x}*",
        "a/*{*,b}",
        R"(a/*""*/b)",
        "{x,*{*,b}}",
        "{x,{*,b}*}",
        "{x,*{,b}*}",
        // Depending on a value.
        R"(*$"{x}"*)",
        R"($"{x}"**)",
        R"(**$"{x}")",
        R"(**$"{x}"**)",
        R"(*$"{x}"**)",
        R"(*$"{x}{x}"*)",
        R"(*$"{x}"$"{x}"*)",
        R"(*$"{x}"*$"{x}"*)",
        R"(*""$"{x}"""*)",
        R"(a/*$"{x}"*/b)",
        R"(*$"{x}"{,b}*)",
        R"({*,**}$"{x}"{*,**})",
    });
    auto const recursive = std::to_array<std::string_view>({ "**",
                                                             "a/**/b",
                                                             "{**,a/**}",
                                                             R"($"{x}"/**)",
                                                             R"(**/$"{x}")",
                                                             R"("a/"**)",
                                                             R"($"{x}/"**/*$"{x}"*)" });
    for (auto const value: values)
    {
        CAPTURE(value);
        for (auto const word: plain)
            for (auto const& pattern: patternsOf(word, value))
            {
                CAPTURE(word, pattern);
                CHECK(!isRecursive(pattern));
                CHECK(pattern.contains('*') != (pattern == "x"));
            }
        for (auto const word: recursive)
            for (auto const& pattern: patternsOf(word, value))
            {
                CAPTURE(word, pattern);
                CHECK(isRecursive(pattern));
            }
    }
    CHECK(patternsOf(R"(*""*)", "").front() == "*");
    CHECK(patternsOf(R"(*$"{x}"*)", "x").front() == "*x***");
}

TEST_CASE("CommandWords: sets that exclude characters")
{
    auto const rows = std::to_array<Row>({
        { .text = "*[^a]", .words = "**[!a]*" },
        { .text = "?[^a]*", .words = "*?[!a]**" },
        { .text = "[ab][^a]", .words = "*[ab][!a]*" },
        { .text = "{*,x}[^a]", .words = "**[!a]**x[!a]*" },
        { .text = "*{[^a],b}", .words = "**[!a]***b*" },
        { .text = "{x,*{[^a],b}}", .words = "<x>**[!a]***b*" },
        // Here the '^' or the bracket stands for itself.
        { .text = "*[a^]", .words = "**[a^]*" },
        { .text = R"(C:\*[\^a])", .words = R"(*C:\*[\^a]*)" },
        { .text = R"(C:\[^a]*)", .words = R"(*C:\[^a]**)" },
    });
    for (auto const& row: rows)
    {
        CAPTURE(row.text);
        CHECK(wordsOf(row.text) == row.words);
    }
}

TEST_CASE("CommandWords: bare words")
{
    auto const rows = std::to_array<Row>({
        { .text = "a", .words = "<a>" },
        { .text = "~/a", .words = "<$0/a>" },
        { .text = "~/{a,b*}", .words = "<$0/a>*$0/b**" },
        { .text = "a{1,2}b", .words = "<a1b><a2b>" },
        { .text = "{[ab],c}", .words = "*[ab]*<c>" },
        { .text = "{x,{}}", .words = "<x><{}>" },
        { .text = "[]*", .words = "*\\[]**" },
        { .text = "[^a]", .words = "*[!a]*" },
        { .text = "[!a]", .words = "*[!a]*" },
        { .text = "[", .words = "<[>" },
        { .text = "{1..x}", .words = "wrong" },
    });
    for (auto const& row: rows)
    {
        CAPTURE(row.text);
        CHECK(wordsOf(row.text) == row.words);
    }
}
