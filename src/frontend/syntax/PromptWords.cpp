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
    static constexpr auto Rules = std::to_array<ExpansionRule>({
        { .start = "$(", .read = &Parser::readSubstitutionIn },
        { .start = "${?}", .read = &Parser::readExitCodeIn },
        { .start = "$?", .read = &Parser::readExitCodeIn },
        { .start = "$", .read = &Parser::readVariableIn },
    });
    return Rules;
}

/// Makes an expression of a text of a command.
/// @param raw The text as it is written.
/// @param place Where it stands.
/// @return A StringLit, or an Interpolation if there are expansions in it.
ExprPtr Parser::expandText(RawString const& raw, ExpansionPlace place)
{
    // Without a row, the escapes are those of files.
    auto const* const escapes = findRow(EscapeRules, place, &EscapeRule::place);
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
        if (rest.size() > 1 && rest.front() == '\\' && escapes == nullptr)
        {
            auto const escape = readEscapeIn(raw.text, raw.text.size() - rest.size(), character);
            text += escape.text;
            advance(escape.length);
            continue;
        }
        if (rest.size() > 1 && rest.front() == '\\' && escapes->characters.contains(rest[1]))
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

/// Reads a `"…"` of the prompt. The current token is its first quote.
/// @param place Whether it stands in a command, where the rules of shells hold, or in an expression.
ExprPtr Parser::parseExpanded(ExpansionPlace place)
{
    auto const start = peek().range;
    auto const hasSpaceBefore = peek().hasSpaceBefore;
    auto const raw =
        _cursor.takeQuoted(place == ExpansionPlace::Expression ? ReadMode::Expression : ReadMode::Command);
    if (!raw)
    {
        failUnclosedString(start,
                           _openString == OpenString::Interpolated ? UnclosedHoleHint : UnclosedStringHint);
        return errorExpr();
    }
    _taken.push_back({ .kind = Token::String,
                       .word = Word::None,
                       .range = spanFrom(start),
                       .isBareWord = false,
                       .hasSpaceBefore = hasSpaceBefore });
    readFirst();
    auto text = expandText(*raw, place);
    text->range = spanFrom(start);
    return text;
}

} // namespace endo::frontend::syntax
