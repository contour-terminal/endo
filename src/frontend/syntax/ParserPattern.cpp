// SPDX-License-Identifier: Apache-2.0
// Patterns.
#include <algorithm>
#include <array>
#include <format>
#include <string>
#include <string_view>
#include <utility>

#include <frontend/syntax/Parser.hpp>
#include <frontend/syntax/Table.hpp>

namespace endo::frontend::syntax
{

namespace
{
    /// The brackets that a pattern starts with.
    constexpr auto PatternBrackets = std::array { Token::RndOpen, Token::BracketOpen, Token::BraceOpen };

    /// The tokens besides words that a literal starts with.
    constexpr auto LiteralStarts = std::array { Token::Number, Token::String, Token::DblQuoteStart };

    /// A token that people write in a list pattern but that has no meaning there.
    struct ListMistake
    {
        Token kind;            ///< The token.
        std::string_view hint; ///< What to write instead.
    };

    constexpr auto ListMistakes = std::array {
        ListMistake { .kind = Token::Comma, .hint = "the elements of a list pattern are separated by ';'" },
        ListMistake { .kind = Token::Ellipsis,
                      .hint = "write 'first :: rest' to name the elements that are left" },
    };

    /// @return Whether a token is a literal that a pattern can be.
    [[nodiscard]] bool startsLiteral(SyntaxToken const& token) noexcept
    {
        return token.word == Word::True || token.word == Word::False
               || std::ranges::contains(LiteralStarts, token.kind);
    }

} // namespace

/// Reads a pattern. Loosest first, it can consist of `a | b`, `a, b`, `pattern as name` and `head :: tail`.
/// @param comma What a comma does.
PatternPtr Parser::parsePattern(CommaMeaning comma)
{
    auto const start = peek().range;
    auto pattern = parsePatternElement();
    if (comma == CommaMeaning::Tuple && at(Token::Comma))
        pattern = parseTuplePatternRest(start, std::move(pattern));
    // Behind a pattern stands a `->` or the like, so a `|` starts no arm there, not even on a new line.
    if (at(Token::Pipe) && continuesConstruct(peek()))
        pattern = parseAlternatives(start, std::move(pattern), comma);
    return pattern;
}

/// Reads the patterns behind the first one of `a | b`.
/// @param start Where the first one starts.
/// @param first The first one.
/// @param comma What a comma does.
PatternPtr Parser::parseAlternatives(SourceRange const& start, PatternPtr first, CommaMeaning comma)
{
    auto alternatives = std::vector<PatternPtr> {};
    alternatives.push_back(std::move(first));
    while (at(Token::Pipe) && continuesConstruct(peek()))
    {
        // In another column it could be meant as a stage of a command, or as an arm around this one.
        auto const isInArm = _armColumns.size() > _layout.firstArms;
        if (peek().isFirstOnLine && isInArm && _armColumns.back() != 0
            && _armColumns.back() != peek().layoutColumn)
            failBesideArms();
        take();
        auto const alternativeStart = peek().range;
        auto alternative = parsePatternElement();
        if (comma == CommaMeaning::Tuple && at(Token::Comma))
            alternative = parseTuplePatternRest(alternativeStart, std::move(alternative));
        alternatives.push_back(std::move(alternative));
    }
    return make<Pattern>(spanFrom(start), OrPattern { .alternatives = std::move(alternatives) });
}

/// Reads the elements of a tuple behind the first one.
/// @param start Where the first one starts.
/// @param first The first one.
PatternPtr Parser::parseTuplePatternRest(SourceRange const& start, PatternPtr first)
{
    auto elements = std::vector<PatternPtr> {};
    elements.push_back(std::move(first));
    while (at(Token::Comma))
    {
        take();
        elements.push_back(parsePatternElement());
    }
    return make<Pattern>(spanFrom(start), TuplePattern { .elements = std::move(elements) });
}

/// Reads a pattern up to a `,` or `|`.
PatternPtr Parser::parsePatternElement()
{
    auto const start = peek().range;
    auto pattern = parsePatternPrimary();
    if (at(Token::ColonColon) && !isBoundary(peek()))
        pattern = parseConsPatternRest(start, std::move(pattern));
    if (atWord(Word::As))
        pattern = parseAsPatternRest(start, std::move(pattern));
    return pattern;
}

/// Reads the rest of `a :: b :: rest` behind the first pattern.
/// @param start Where the first pattern starts.
/// @param first The first pattern.
PatternPtr Parser::parseConsPatternRest(SourceRange const& start, PatternPtr first)
{
    auto const nesting = Nesting { *this };
    take();
    auto const tailStart = peek().range;
    auto tail = parsePatternPrimary();
    if (at(Token::ColonColon) && !isBoundary(peek()))
        tail = parseConsPatternRest(tailStart, std::move(tail));
    return make<Pattern>(spanFrom(start), ConsPattern { .head = std::move(first), .tail = std::move(tail) });
}

/// Reads the `as name` behind a pattern.
/// @param start Where the pattern starts.
/// @param pattern The pattern.
PatternPtr Parser::parseAsPatternRest(SourceRange const& start, PatternPtr pattern)
{
    take();
    auto const isWord = peek().isName() && !isBoundary(peek());
    // `_` is no name, so it would name nothing.
    auto const isIgnored = isWord && peek().text == "_";
    if (!isWord || isIgnored)
    {
        failExpected("a name after 'as'", isIgnored ? "leave out 'as _'" : "");
        return pattern;
    }
    auto name = parseNamePattern();
    return make<Pattern>(spanFrom(start),
                         AsPattern { .pattern = std::move(pattern), .name = std::move(name) });
}

/// Reads a pattern without operators.
PatternPtr Parser::parsePatternPrimary()
{
    if (_failed)
        return errorPattern();
    auto const nesting = Nesting { *this };
    auto const& token = peek();
    if (!isBoundary(token))
    {
        if (at(Token::RndOpen))
            return parseParenPattern(Annotation::Forbidden).pattern;
        if (at(Token::BracketOpen))
            return parseListPattern();
        if (at(Token::BraceOpen))
            return parseRecordPattern();
        if (startsLiteral(token))
            return parseLiteralPattern();
        if (token.isName())
            return isCapitalized(token.text) ? parseConstructorPattern() : parseNamePattern();
        failReservedAs();
        if (token.word != Word::None)
            failWordAsName();
    }
    failExpected("a name or pattern");
    return errorPattern();
}

/// `x` or `_`
PatternPtr Parser::parseNamePattern()
{
    // `ref x` makes a cell wherever it stands.
    if (peek().text == "ref")
        failWordAsName();
    auto const range = peek().range;
    auto name = peek().text;
    take();
    if (name == "_")
        return make<Pattern>(range, WildcardPattern {});
    noteName(name);
    return make<Pattern>(range, NamePattern { .name = std::move(name) });
}

/// `1`, `"a"` or `true`
PatternPtr Parser::parseLiteralPattern()
{
    auto const isString = at(Token::String) || at(Token::DblQuoteStart);
    auto literal = isString ? parsePlainString() : (this->*findPrimaryRule(peek())->parse)();
    auto const range = literal->range;
    return make<Pattern>(range, LiteralPattern { .literal = std::move(literal) });
}

/// Reads a name with the modules in front of it, such as `Color.Red`. The current token is a name.
std::string Parser::parseDottedName()
{
    auto name = peek().text;
    take();
    while (at(Token::Dot) && _cursor.next().isName())
    {
        take();
        name += std::format(".{}", peek().text);
        take();
    }
    return name;
}

/// `Some x` or `Color.Red`
PatternPtr Parser::parseConstructorPattern()
{
    auto const start = peek().range;
    auto name = parseDottedName();

    auto const& token = peek();
    auto const hasArgument =
        !isBoundary(token)
        && (token.isName() || startsLiteral(token) || std::ranges::contains(PatternBrackets, token.kind));
    auto argument = hasArgument ? parsePatternPrimary() : PatternPtr {};
    return make<Pattern>(spanFrom(start),
                         ConstructorPattern { .name = std::move(name), .argument = std::move(argument) });
}

/// `()`, `(a, b)`, `(a)` or, as a parameter, `(a: type)`
Parser::AnnotatedPattern Parser::parseParenPattern(Annotation annotation)
{
    auto const opening = Opening { .text = "(", .range = peek().range };
    auto const scope = LayoutScope { *this, bracketLayout(Semicolon::EndsElement) };
    take();
    if (at(Token::RndClose))
    {
        take();
        auto const range = spanFrom(opening.range);
        return { .pattern = make<Pattern>(range, LiteralPattern { .literal = make<Expr>(range, UnitLit {}) }),
                 .type = nullptr,
                 .passing = Passing::Look };
    }

    auto pattern = parsePattern();
    auto const isAnnotated = annotation == Annotation::Allowed && at(Token::Colon);
    auto [passing, type] = isAnnotated ? parsePassedAnnotation() : PassedType {};
    expect(Token::RndClose,
           "to close",
           opening,
           isAnnotated && at(Token::Comma)
               ? "each parameter stands in parentheses of its own: (x: i64) (y: i64)"
               : "");
    if (std::holds_alternative<TuplePattern>(pattern->node) && !isAnnotated)
        pattern->range = spanFrom(opening.range);
    return { .pattern = std::move(pattern), .type = std::move(type), .passing = passing };
}

/// `[a; b]`
PatternPtr Parser::parseListPattern()
{
    auto const opening = Opening { .text = "[", .range = peek().range };
    auto const scope = LayoutScope { *this, bracketLayout(Semicolon::EndsElement) };
    take();
    auto elements = std::vector<PatternPtr> {};
    while (!at(Token::BracketClose) && !_failed)
    {
        elements.push_back(parsePattern(CommaMeaning::EndsPattern));
        if (!at(Token::Semicolon))
            break;
        take();
    }
    auto const* const mistake = findRow(ListMistakes, peek().kind, &ListMistake::kind);
    expect(
        Token::BracketClose, "to close", opening, mistake != nullptr ? mistake->hint : std::string_view {});
    return make<Pattern>(spanFrom(opening.range), ListPattern { .elements = std::move(elements) });
}

/// `{ x; y = pattern; _ }`
PatternPtr Parser::parseRecordPattern()
{
    auto const opening = Opening { .text = "{", .range = peek().range };
    auto const outside = LayoutScope { *this, bracketLayout(Semicolon::EndsElement) };
    take();
    auto record = RecordPattern { .fields = {}, .others = OtherFields::Unmentioned };
    {
        auto const scope = LayoutScope { *this, fieldLayout(Semicolon::EndsElement) };
        while (!at(Token::BraceClose) && !_failed)
        {
            _layout.anchor = peek().serial;
            if (at(Token::Identifier) && peek().text == "_")
            {
                record.others = OtherFields::Ignored;
                take();
            }
            else
            {
                record.fields.push_back(parseFieldPattern());
            }
            if (!endField())
                break;
        }
    }
    if (record.fields.empty() && record.others == OtherFields::Unmentioned)
        failExpected("the name of a field");
    expect(Token::BraceClose,
           "to close",
           opening,
           at(Token::Comma) ? "the fields of a record are separated by ';'"
                            : "write a field as name, or as name = pattern");
    return make<Pattern>(spanFrom(opening.range), std::move(record));
}

/// `x` or `x = pattern`
FieldPattern Parser::parseFieldPattern()
{
    auto const start = peek().range;
    auto name = peek().text;
    // As in a record, a field can have the name of a keyword, but there is no variable of that name.
    if (!at(Token::Identifier) || (!peek().isName() && _cursor.next().kind != Token::Equal))
        failExpected("the name of a field");
    take();
    if (!at(Token::Equal))
    {
        noteName(name);
        auto pattern = make<Pattern>(spanFrom(start), NamePattern { name });
        return { .range = spanFrom(start),
                 .name = std::move(name),
                 .form = FieldForm::Bare,
                 .pattern = std::move(pattern) };
    }
    take();
    auto pattern = parsePattern(CommaMeaning::EndsPattern);
    return { .range = spanFrom(start),
             .name = std::move(name),
             .form = FieldForm::WithValue,
             .pattern = std::move(pattern) };
}

} // namespace endo::frontend::syntax
