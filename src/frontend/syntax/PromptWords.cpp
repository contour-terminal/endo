// SPDX-License-Identifier: Apache-2.0
#include <array>
#include <cstddef>
#include <format>
#include <iterator>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <frontend/Utf8.hpp>
#include <frontend/syntax/Parser.hpp>
#include <frontend/syntax/PromptText.hpp>
#include <frontend/syntax/PromptWords.hpp>
#include <frontend/syntax/Table.hpp>

namespace endo::frontend::syntax
{

namespace
{
    /// The characters that a `\` in front of them makes plain text. Everywhere else it stands for itself.
    struct EscapeRule
    {
        ExpansionPlace place;        ///< Where.
        std::string_view characters; ///< The characters. A line break disappears together with the `\`.
    };

    constexpr auto EscapeRules = std::array {
        EscapeRule { .place = ExpansionPlace::DoubleQuotes, .characters = "$`\"\\\n" },
        EscapeRule { .place = ExpansionPlace::HereDocument, .characters = "$`\\\n" },
    };

    /// @return What a shell would replace at the start of a text; empty if there is nothing.
    [[nodiscard]] std::string_view replacedAtStart(std::string_view text) noexcept
    {
        if (text.starts_with('`'))
            return text.substr(0, 1);
        if (!text.starts_with('$') || text.size() == 1)
            return {};
        if (auto const name = simpleName(text.substr(1)); !name.empty())
            return text.substr(0, name.size() + 1);
        auto const isSpecial = std::string_view { "{(?@*#!$-0123456789" }.contains(text[1]);
        return text.substr(0, isSpecial ? 2 : 0);
    }
} // namespace

SourceRange placeBehind(std::string_view text, SourceRange start) noexcept
{
    while (!text.empty())
    {
        auto const [character, length] = firstCharacterOf(text);
        start.column = character == U'\n' ? 1 : start.column + 1;
        start.line += character == U'\n' ? 1 : 0;
        text.remove_prefix(length);
    }
    return start;
}

/// @return What is expanded in texts, longer starts first.
std::span<ExpansionRule const> Parser::expansionRules() noexcept
{
    return {};
}

/// Makes an expression of a text of a command.
/// @param raw The text as it is written.
/// @param place Where it stands.
/// @return A StringLit, or an Interpolation if there are expansions in it.
ExprPtr Parser::expandText(RawString const& raw, ExpansionPlace place)
{
    auto const& escaped = findRow(EscapeRules, place, &EscapeRule::place)->characters;
    auto parts = std::vector<ExprPtr> {};
    auto text = std::string {};
    auto rest = std::string_view { raw.text };
    auto here = raw.range;
    auto textStart = here;
    auto const advance = [&](std::size_t length) {
        here = placeBehind(rest.substr(0, length), here);
        rest.remove_prefix(length);
    };
    auto const makeText = [&] {
        textStart.endLine = here.line;
        textStart.endColumn = here.column;
        return make<Expr>(textStart, StringLit { .value = std::exchange(text, {}) });
    };
    while (!rest.empty() && !_failed)
    {
        auto const character = SourceRange {
            .line = here.line, .column = here.column, .endLine = here.line, .endColumn = here.column + 1
        };
        auto const rules = expansionRules();
        auto const* const rule =
            findRowIf(rules, [&](ExpansionRule const& row) { return rest.starts_with(row.start); });
        auto expansion = std::vector<ExprPtr> {};
        auto const length =
            rule == nullptr ? std::size_t { 0 } : (this->*rule->read)(rest, place, character, expansion);
        if (length > 0)
        {
            if (!text.empty())
                parts.push_back(makeText());
            std::ranges::move(expansion, std::back_inserter(parts));
            advance(length);
            textStart = here;
            continue;
        }
        if (rest.size() > 1 && rest.front() == '\\' && escaped.contains(rest[1]))
        {
            if (rest[1] != '\n')
                text += rest[1];
            advance(2);
            continue;
        }
        if (auto const replaced = replacedAtStart(rest); !replaced.empty())
            fail(character,
                 std::format("'{}' in a string is not supported yet", replaced),
                 std::format("write \\{} for the character", replaced.front()));
        auto const [value, size] = firstCharacterOf(rest);
        text += value == ReplacementCharacter ? std::string_view { "\uFFFD" } : rest.substr(0, size);
        advance(size);
    }
    if (parts.empty())
        return makeText();
    if (!text.empty())
        parts.push_back(makeText());
    // Later the parts are joined one after the other, so each is a level.
    auto const extraLevels = parts.size();
    return make<Expr>(raw.range, Interpolation { .parts = std::move(parts) }, extraLevels);
}

/// Reads a `"…"` in a command of the prompt, where the rules of shells hold. The current token is its first
/// quote.
ExprPtr Parser::parseShellQuoted()
{
    auto const start = peek().range;
    auto const raw = _cursor.takeQuoted();
    if (!raw)
    {
        failUnclosedString(start);
        return errorExpr();
    }
    readFirst();
    auto text = expandText(*raw, ExpansionPlace::DoubleQuotes);
    text->range = spanFrom(start);
    return text;
}

} // namespace endo::frontend::syntax
