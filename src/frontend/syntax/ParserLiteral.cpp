// SPDX-License-Identifier: Apache-2.0
// Numbers and strings.
#include <array>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include <frontend/syntax/Parser.hpp>
#include <frontend/syntax/Table.hpp>

namespace endo::frontend::syntax
{

namespace
{
    /// @return Whether the digits of a number are complete. The lexer accepts `0x` and `1.5e+`.
    [[nodiscard]] bool isCompleteNumber(std::string_view text) noexcept
    {
        constexpr auto PrefixLength = std::size_t { 2 };
        if (text.starts_with('-'))
            text.remove_prefix(1);
        auto const hasPrefix = text.size() >= PrefixLength && text.front() == '0'
                               && std::string_view { "xXoObB" }.contains(text[1]);
        return hasPrefix ? text.size() > PrefixLength : text.back() >= '0' && text.back() <= '9';
    }

    /// The longest string that a message repeats in full, in bytes.
    constexpr auto MaxRepeatedString = std::size_t { 80 };

    /// @return Text as it is written in an interpolated string.
    [[nodiscard]] std::string escaped(std::string_view text)
    {
        struct Escape
        {
            char character;
            std::string_view written;
        };

        static constexpr auto Escapes = std::array {
            Escape { .character = '"', .written = "\\\"" }, Escape { .character = '\\', .written = "\\\\" },
            Escape { .character = '\n', .written = "\\n" }, Escape { .character = '\r', .written = "\\r" },
            Escape { .character = '\t', .written = "\\t" }, Escape { .character = '{', .written = "{{" },
            Escape { .character = '}', .written = "}}" },
        };
        auto result = std::string {};
        for (auto const character: text)
        {
            auto const* const escape = findRow(Escapes, character, &Escape::character);
            if (escape != nullptr)
                result += escape->written;
            else
                result += character;
        }
        return result;
    }
} // namespace

/// A number, with its unit if one follows directly.
ExprPtr Parser::parseNumber()
{
    auto const start = peek().range;
    auto text = peek().text;
    take();

    // `0B` is no bytes, not the start of a binary number.
    if (text == "0B" || text == "-0B")
    {
        text.pop_back();
        return make<Expr>(start, NumberLit { .text = std::move(text), .unit = Unit::Bytes });
    }
    if (!isCompleteNumber(text))
        fail(start, std::format("the number '{}' is not complete", text), "write the digits behind it");

    auto unit = std::optional<Unit> {};
    if (at(Token::Identifier) && !peek().hasSpaceBefore)
    {
        auto const* const info = findRow(UnitInfos, peek().text, &UnitInfo::name);
        if (info != nullptr)
            unit = info->unit;
        else
            fail(
                peek().range,
                std::format("{} is not a unit", describe(peek())),
                "the units are B, KB, MB, GB and TB for sizes, and ms, s, min and h for times; a name cannot "
                "start with a digit");
        take();
    }
    return make<Expr>(spanFrom(start), NumberLit { .text = std::move(text), .unit = unit });
}

ExprPtr Parser::parseBool()
{
    auto const range = peek().range;
    auto const value = peek().word == Word::True;
    take();
    return make<Expr>(range, BoolLit { .value = value });
}

/// `'text'`
ExprPtr Parser::parseSingleQuoted()
{
    if (_ticks == TickMeaning::TypeName)
        failSingleQuotes();
    auto const range = peek().range;
    auto value = peek().text;
    take();
    return make<Expr>(range, StringLit { .value = std::move(value) });
}

/// `"text"`
ExprPtr Parser::parseDoubleQuoted()
{
    auto const start = peek().range;
    auto const outside = std::exchange(_openString, OpenString::Plain);
    take();

    // At the prompt, `$name` is replaced in such a string. Here that is an error, whose message shows how
    // to write the whole string.
    auto value = std::string {};
    auto replacement = std::string {};
    auto variable = std::optional<SyntaxToken> {};
    while (at(Token::StringFragment) || at(Token::DollarName) || at(Token::DollarBraceName))
    {
        if (at(Token::StringFragment))
        {
            value += peek().text;
            replacement += escaped(peek().text);
        }
        else
        {
            replacement += std::format("{{{}}}", peek().text);
            if (!variable)
                variable = peek();
        }
        take();
    }
    if (at(Token::EndOfInput) || at(Token::Invalid))
        failUnclosedString(start,
                           outside == OpenString::Interpolated
                               ? "if this quote ends the string around it, a '}' is missing before it"
                               : UnclosedStringHint);
    else if (!at(Token::DblQuoteEnd))
        failExpected("the end of the string");
    take();
    _openString = outside;

    if (variable && !_failed)
        report(variable->range,
               replacement.size() <= MaxRepeatedString
                   ? std::format(
                         "{} is not replaced in this string; use $\"{}\"", describe(*variable), replacement)
                   : std::format("{} is not replaced in this string; use $\"…{{{}}}…\"",
                                 describe(*variable),
                                 variable->text),
               "write \\$ for a dollar sign");
    return make<Expr>(spanFrom(start), StringLit { .value = std::move(value) });
}

/// `$"text {expression} text"`
ExprPtr Parser::parseInterpolated()
{
    auto const start = peek().range;
    if (_openString == OpenString::Interpolated)
        fail(start,
             "an interpolated string cannot stand inside of another one",
             "give the inner one a name with 'let' first");
    auto const outside = std::exchange(_openString, OpenString::Interpolated);
    take();

    auto parts = std::vector<ExprPtr> {};
    while (at(Token::StringFragment) || at(Token::FStringExprStart))
        parts.push_back(at(Token::StringFragment) ? parseSingleQuoted() : parseHole());
    if (!at(Token::FStringEnd))
        failUnclosedString(start);
    take();
    _openString = outside;

    // Later the parts are joined one after the other, so each is a level.
    auto const extraLevels = parts.size();
    return make<Expr>(spanFrom(start), Interpolation { .parts = std::move(parts) }, extraLevels);
}

/// `{expression}` in an interpolated string.
ExprPtr Parser::parseHole()
{
    auto const opening = Opening { .text = "{", .range = peek().range };
    auto const scope = LayoutScope { *this, bracketLayout(Semicolon::EndsStatement) };
    take();
    auto expr = parseElement();
    expect(Token::FStringExprEnd, "to close", opening, "write {{ for a brace that is text");
    return expr;
}

/// `'n`. Only types and conditions have these; elsewhere a `'` starts a string.
ExprPtr Parser::parseValueParameter()
{
    auto const range = peek().range;
    auto const quote = SourceRange { .line = range.endLine,
                                     .column = range.endColumn,
                                     .endLine = range.endLine,
                                     .endColumn = range.endColumn };
    if (_cursor.characterAt(quote) == U'\'')
        failSingleQuotes();
    auto name = peek().text;
    take();
    return make<Expr>(range, ValueParameter { .name = std::move(name) });
}

} // namespace endo::frontend::syntax
