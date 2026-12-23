// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <format>
#include <string>
#include <string_view>
#include <variant>

#include <frontend/check/CommandWords.hpp>
#include <frontend/syntax/CommandWord.hpp>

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

} // namespace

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
