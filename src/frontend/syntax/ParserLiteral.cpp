// SPDX-License-Identifier: Apache-2.0
// Numbers and strings.
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <frontend/Utf8.hpp>
#include <frontend/syntax/Parser.hpp>
#include <frontend/syntax/ShellText.hpp>
#include <frontend/syntax/StringEscape.hpp>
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

    /// ReplacementCharacter in a string.
    constexpr auto Replacement = std::string_view { "\uFFFD" };

    /// The strings in which something is special.
    enum class StringKind : uint8_t
    {
        Plain,        ///< `"…"`
        Interpolated, ///< `$"…"`
    };

    /// Something in a string that a shell would replace. In the texts, `{}` stands for what is written, or
    /// for what to write instead.
    struct ShellReplacement
    {
        /// How it is found.
        enum class Kind : uint8_t
        {
            Variable,     ///< `$name`
            Braced,       ///< `${…}`
            Substitution, ///< `$(…)`
            Backticks,    ///< A command between backticks.
            Special,      ///< `$@` and the like.
            Position,     ///< `$1`
        };

        Kind kind;                         ///< How it is found.
        std::string_view characters;       ///< For Special, the characters behind the `$`.
        std::optional<StringKind> onlyIn;  ///< The only kind of string in which it is a mistake, if any.
        std::string_view message;          ///< What is wrong.
        std::string_view plainHint;        ///< What to write instead in `"…"`.
        std::string_view interpolatedHint; ///< What to write instead in `$"…"`.
        std::string_view textHint;         ///< What to write if there is no value to write instead.
    };

    using enum ShellReplacement::Kind;

    constexpr auto NotReplaced = std::string_view { "'{}' is not replaced in this string" };
    constexpr auto ArgumentsHint =
        std::string_view { "the arguments of a script are in the list 'args'; write \\$ for a dollar sign" };
    constexpr auto DollarHint = std::string_view { "write \\$ for a dollar sign" };

    constexpr auto ShellReplacements = std::array {
        ShellReplacement { .kind = Variable,
                           .characters = {},
                           .onlyIn = std::nullopt,
                           .message = NotReplaced,
                           .plainHint = DollarHint,
                           .interpolatedHint = "write {} for the value, or \\$ for a dollar sign",
                           .textHint = {} },
        ShellReplacement { .kind = Braced,
                           .characters = {},
                           .onlyIn = std::nullopt,
                           .message = "'${…}' is not available in files",
                           .plainHint = "write $\"…{name}…\" for a value, or \\$ for a dollar sign",
                           .interpolatedHint =
                               "write {} for the value, or \\${} for a dollar sign in front of it",
                           .textHint = {} },
        ShellReplacement { .kind = Substitution,
                           .characters = {},
                           .onlyIn = std::nullopt,
                           .message = "'$(…)' is not available in files",
                           .plainHint = "write $\"…{}…\", or \\$ for a dollar sign",
                           .interpolatedHint = "write {}, or \\$ for a dollar sign",
                           .textHint = DollarHint },
        ShellReplacement { .kind = Backticks,
                           .characters = {},
                           .onlyIn = std::nullopt,
                           .message = "backticks are not available in files",
                           .plainHint = "write $\"…{}…\", or \\` for a backtick",
                           .interpolatedHint = "write {}, or \\` for a backtick",
                           .textHint = "write \\` for a backtick" },
        ShellReplacement { .kind = Special,
                           .characters = "@*#",
                           .onlyIn = std::nullopt,
                           .message = NotReplaced,
                           .plainHint = ArgumentsHint,
                           .interpolatedHint = ArgumentsHint,
                           .textHint = {} },
        ShellReplacement { .kind = Special,
                           .characters = "?$!",
                           .onlyIn = StringKind::Plain,
                           .message = "'{}' is only available at the prompt",
                           .plainHint = DollarHint,
                           .interpolatedHint = {},
                           .textHint = {} },
        ShellReplacement { .kind = Position,
                           .characters = {},
                           .onlyIn = StringKind::Plain,
                           .message = NotReplaced,
                           .plainHint = ArgumentsHint,
                           .interpolatedHint = {},
                           .textHint = {} },
    };

    /// @param source The source from a place in a string on.
    /// @return The replacement of a shell that starts there, or null.
    [[nodiscard]] ShellReplacement const* findReplacement(std::string_view source, StringKind string) noexcept
    {
        auto const at = [&](std::size_t index) {
            return index < source.size() ? source[index] : '\0';
        };
        auto const startsHere = [&](ShellReplacement const& row) {
            if (row.kind == Backticks)
                return at(0) == '`';
            if (at(0) != '$' || (row.onlyIn && row.onlyIn != string))
                return false;
            switch (row.kind)
            {
                case Variable: return isLetter(at(1)) || at(1) == '_';
                case Braced: return at(1) == '{';
                case Substitution: return at(1) == '(';
                case Special: return at(1) != '\0' && row.characters.contains(at(1));
                case Position: return at(1) >= '1' && at(1) <= '9' && !isDigit(at(2));
                case Backticks: break; // see above
            }
            return false;
        };
        return findRowIf(ShellReplacements, startsHere);
    }

    /// @param source The source from the `$` of a variable on, or from the brace behind it.
    /// @return The name of the variable; empty if none is there.
    [[nodiscard]] std::string_view variableNameIn(std::string_view source) noexcept
    {
        source.remove_prefix(1);
        auto const isPart = [](char character) {
            return isLetter(character) || isDigit(character) || character == '_';
        };
        return source.substr(
            0, static_cast<std::size_t>(std::ranges::distance(source | std::views::take_while(isPart))));
    }

    /// @return What stands in place of a replacement of a shell in an interpolated string.
    ///         Empty if there is none.
    [[nodiscard]] std::string valueInsteadOf(ShellReplacement const& found,
                                             std::string_view source,
                                             StringKind string)
    {
        if (found.kind == Variable)
            return std::format("{{{}}}", likelyExpression(variableNameIn(source)));
        if (found.kind != Braced)
        {
            auto const place = string == StringKind::Plain ? SubstitutionPlace::PlainString
                                                           : SubstitutionPlace::Interpolated;
            auto const expression = readSubstitution(source, place).expression;
            return expression.empty() ? expression : std::format("{{{}}}", expression);
        }
        auto const name = variableNameIn(source.substr(1));
        auto const isWhole = !name.empty() && source.substr(name.size() + 2).starts_with('}');
        return std::format("{{{}}}", isWhole ? likelyExpression(name) : "…");
    }

    /// What is wrong with a string.
    struct StringMistake
    {
        SourceRange range;   ///< Where.
        std::string message; ///< What is wrong.
        std::string hint;    ///< What to write instead.
    };

    /// @param found What a shell would replace.
    /// @param source The source from there on.
    /// @param range Where it starts.
    /// @param string The kind of string that it stands in.
    [[nodiscard]] StringMistake mistakeFor(ShellReplacement const& found,
                                           std::string_view source,
                                           SourceRange range,
                                           StringKind string)
    {
        auto const written = source.substr(0, found.kind == Variable ? variableNameIn(source).size() + 1 : 2);
        range.endLine = range.line;
        range.endColumn =
            range.column + (found.kind == Backticks ? 1 : static_cast<uint32_t>(written.size()));
        auto const value = valueInsteadOf(found, source, string);
        auto const hint = string == StringKind::Plain ? found.plainHint : found.interpolatedHint;
        return { .range = range,
                 .message = filled(found.message, written),
                 .hint = filled(value.empty() ? found.textHint : hint, value) };
    }

    /// @return The place behind a text.
    /// @param start Where the text starts.
    [[nodiscard]] SourceRange placeBehind(std::string_view text, SourceRange start) noexcept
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

    /// The text between two values in a string.
    struct StringPart
    {
        std::string text;                     ///< What it stands for.
        std::optional<StringMistake> mistake; ///< The first mistake in it.
    };

    /// Reads a fragment of a string from the source. The lexer has only found out where it ends: it does not
    /// know `\$` in an interpolated string, and its text does not tell whether a `$` had a backslash.
    /// @param fragment The token.
    /// @param string The kind of string that it stands in.
    [[nodiscard]] StringPart readFragment(SyntaxToken const& fragment, StringKind string)
    {
        auto part = StringPart {};
        auto rest = fragment.source;
        auto const isInterpolated = string == StringKind::Interpolated;
        while (!rest.empty() && rest.front() != '"')
        {
            auto const isAtStart = rest.size() == fragment.source.size();
            auto const isBrace = isInterpolated && Braces.contains(rest.front());
            auto const isDoubled = rest.size() > 1 && rest[1] == rest.front();
            // The hole, or in the other kind of string the next token.
            if (isBrace ? rest.front() == '{' && !isDoubled
                        : !isInterpolated && !isAtStart && (rest.front() == '$' || rest.front() == '`'))
                break;
            auto const* const found = part.mistake ? nullptr : findReplacement(rest, string);
            if (found != nullptr)
                part.mistake =
                    mistakeFor(*found,
                               rest,
                               placeBehind(fragment.source.substr(0, fragment.source.size() - rest.size()),
                                           fragment.range),
                               string);
            if (isBrace)
            {
                part.text += rest.front();
                rest.remove_prefix(isDoubled ? 2 : 1);
                continue;
            }
            if (rest.front() == '\\' && rest.size() > 1)
            {
                auto const* const escape = findRow(StringEscapes, rest[1], &StringEscape::written);
                auto const isEscapedBrace = isInterpolated && Braces.contains(rest[1]);
                if (escape != nullptr || isEscapedBrace)
                {
                    part.text += escape != nullptr ? escape->is : rest.substr(1, 1);
                    rest.remove_prefix(2);
                    continue;
                }
                // Before anything else, a backslash is text.
                part.text += '\\';
                rest.remove_prefix(1);
            }
            auto const [character, length] = firstCharacterOf(rest);
            part.text += character == ReplacementCharacter ? Replacement : rest.substr(0, length);
            rest.remove_prefix(length);
        }
        return part;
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
    auto mistake = std::optional<StringMistake> {};
    while (!at(Token::DblQuoteEnd) && !at(Token::EndOfInput))
    {
        auto const source = peek().source;
        auto const* const found = findReplacement(source, StringKind::Plain);
        auto text = std::string {};
        if (at(Token::StringFragment))
        {
            auto part = readFragment(peek(), StringKind::Plain);
            text = std::move(part.text);
            if (!mistake && !variable)
                mistake = std::move(part.mistake);
        }
        else if (at(Token::DollarName) || at(Token::DollarBraceName))
        {
            replacement += std::format("{{{}}}", likelyExpression(peek().text));
            if (!variable && !mistake)
                variable = peek();
        }
        else if (found == nullptr && at(Token::DollarNumber))
        {
            text = shownText(peek());
        }
        else if (found == nullptr)
        {
            break;
        }
        else if (found->kind == Special || found->kind == Position)
        {
            if (!mistake && !variable)
                mistake = mistakeFor(*found, source, peek().range, StringKind::Plain);
        }
        else
        {
            // The lexer goes on as in a command, so the end of the string is not known.
            auto wrong = mistakeFor(*found, source, peek().range, StringKind::Plain);
            fail(wrong.range, std::move(wrong.message), std::move(wrong.hint));
        }
        value += text;
        replacement += interpolatedText(text);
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

    if (mistake && !_failed)
        report(mistake->range, std::move(mistake->message), std::move(mistake->hint));
    if (variable && !_failed)
        report(variable->range,
               replacement.size() <= MaxRepeatedString
                   ? std::format(
                         "{} is not replaced in this string; use $\"{}\"", describe(*variable), replacement)
                   : std::format("{} is not replaced in this string; use $\"…{{{}}}…\"",
                                 describe(*variable),
                                 likelyExpression(variable->text)),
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
    auto mistake = std::optional<StringMistake> {};
    while (at(Token::StringFragment) || at(Token::FStringExprStart))
    {
        if (at(Token::FStringExprStart))
        {
            parts.push_back(parseHole());
            continue;
        }
        auto const range = peek().range;
        auto part = readFragment(peek(), StringKind::Interpolated);
        take();
        // What a shell can do with a variable, as in `${x:-y}`, is no expression, and neither is `${type}`.
        auto const isBeforeHole = part.text.ends_with('$') && at(Token::FStringExprStart);
        auto const isVariable =
            isBeforeHole && _cursor.next().isName() && _cursor.ahead(2).kind == Token::FStringExprEnd;
        parts.push_back(make<Expr>(range, StringLit { .value = std::move(part.text) }));
        if (!mistake)
            mistake = std::move(part.mistake);
        if (mistake && isBeforeHole && !isVariable)
            fail(mistake->range, std::move(mistake->message), std::move(mistake->hint));
    }
    if (!at(Token::FStringEnd))
        failUnclosedString(start);
    take();
    _openString = outside;

    if (mistake && !_failed)
        report(mistake->range, std::move(mistake->message), std::move(mistake->hint));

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
    auto expr = parseExpr();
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
