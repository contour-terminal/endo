// SPDX-License-Identifier: Apache-2.0
// Patterns and types. For now only simple ones; the others are reported as not supported.
#include <algorithm>
#include <array>
#include <format>
#include <string_view>
#include <utility>

#include <frontend/syntax/Parser.hpp>

namespace endo::frontend::syntax
{

namespace
{
    /// The brackets that a pattern starts with.
    constexpr auto PatternBrackets = std::array { Token::RndOpen, Token::BracketOpen, Token::BraceOpen };

    /// The tokens that belong to types and that a later stage reads.
    constexpr auto LaterTypeTokens = std::array { Token::Less,    Token::Arrow,     Token::Star,
                                                  Token::RndOpen, Token::BraceOpen, Token::TypeVar };

    /// The tokens besides words that a literal starts with.
    constexpr auto LiteralStarts = std::array { Token::Number, Token::String, Token::DblQuoteStart };

    /// @return Whether a token is a literal that a pattern can be.
    [[nodiscard]] bool startsLiteral(SyntaxToken const& token) noexcept
    {
        return token.word == Word::True || token.word == Word::False
               || std::ranges::contains(LiteralStarts, token.kind);
    }

    /// @return Whether a name is that of a case of a union, which starts with a capital letter.
    [[nodiscard]] bool isCapitalized(std::string_view name) noexcept
    {
        return !name.empty() && name.front() >= 'A' && name.front() <= 'Z';
    }
} // namespace

/// Reads a pattern. Loosest first, it can consist of `pattern as name`, `a | b`, `a, b` and `head :: tail`.
/// @param comma What a comma does.
PatternPtr Parser::parsePattern(CommaMeaning comma)
{
    auto const start = peek().range;
    auto pattern = parseConsPattern();
    if (comma == CommaMeaning::Tuple && at(Token::Comma))
        pattern = parseTuplePatternRest(start, std::move(pattern));
    // Behind a pattern stands a `->` or the like, so a `|` starts no arm there, not even on a new line.
    if (at(Token::Pipe) && continuesConstruct(peek()))
        pattern = parseAlternatives(start, std::move(pattern), comma);
    if (!atWord(Word::As))
        return pattern;

    take();
    if (!peek().isName() || isBoundary(peek()))
        failExpected("a name after 'as'");
    auto name = parseNamePattern();
    return make<Pattern>(spanFrom(start),
                         AsPattern { .pattern = std::move(pattern), .name = std::move(name) });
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
        take();
        auto const alternativeStart = peek().range;
        auto alternative = parseConsPattern();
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
        elements.push_back(parseConsPattern());
    }
    return make<Pattern>(spanFrom(start), TuplePattern { .elements = std::move(elements) });
}

/// Reads a pattern, or `head :: tail`.
PatternPtr Parser::parseConsPattern()
{
    auto const start = peek().range;
    auto head = parsePatternPrimary();
    if (!at(Token::ColonColon) || isBoundary(peek()))
        return head;

    auto const nesting = Nesting { *this };
    take();
    auto tail = parseConsPattern();
    return make<Pattern>(spanFrom(start), ConsPattern { .head = std::move(head), .tail = std::move(tail) });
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
        if (token.word != Word::None)
            failExpected("a name",
                         std::format("{} is a word of the language; choose another name", describe(token)));
    }
    failExpected("a name or pattern");
    return errorPattern();
}

/// `x` or `_`
PatternPtr Parser::parseNamePattern()
{
    auto const range = peek().range;
    auto name = peek().text;
    take();
    if (name == "_")
        return make<Pattern>(range, WildcardPattern {});
    return make<Pattern>(range, NamePattern { .name = std::move(name) });
}

/// `1`, `"a"` or `true`
PatternPtr Parser::parseLiteralPattern()
{
    auto const* const rule = findPrimaryRule(peek());
    auto literal = (this->*rule->parse)();
    auto const range = literal->range;
    return make<Pattern>(range, LiteralPattern { .literal = std::move(literal) });
}

/// `Some x` or `Color.Red`
PatternPtr Parser::parseConstructorPattern()
{
    auto const start = peek().range;
    auto name = peek().text;
    take();
    while (at(Token::Dot) && _cursor.next().isName())
    {
        take();
        name += std::format(".{}", peek().text);
        take();
    }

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
                 .type = nullptr };
    }

    auto pattern = parsePattern();
    auto const isAnnotated = annotation == Annotation::Allowed && at(Token::Colon);
    auto type = isAnnotated ? parseTypeAnnotation() : TypePtr {};
    expect(Token::RndClose,
           "to close",
           opening,
           isAnnotated && at(Token::Comma)
               ? "each parameter stands in parentheses of its own: (x: i64) (y: i64)"
               : "");
    if (std::holds_alternative<TuplePattern>(pattern->node) && !isAnnotated)
        pattern->range = spanFrom(opening.range);
    return { .pattern = std::move(pattern), .type = std::move(type) };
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
    expect(Token::BracketClose,
           "to close",
           opening,
           at(Token::Comma)      ? "the elements of a list pattern are separated by ';'"
           : at(Token::Ellipsis) ? "write 'first :: rest' to name the elements that are left"
                                 : "");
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
    auto pattern = PatternPtr {};
    if (at(Token::Equal))
    {
        take();
        pattern = parsePattern(CommaMeaning::EndsPattern);
    }
    return { .range = spanFrom(start), .name = std::move(name), .pattern = std::move(pattern) };
}

/// Reads the `:` and the type behind it.
/// @param arrow What a `->` behind the type means.
TypePtr Parser::parseTypeAnnotation(ArrowMeaning arrow)
{
    // The token behind the `:` is read when the `:` is taken, and there a tick starts a type name.
    _cursor.lexer().setTickMeaning(TickMeaning::TypeName);
    take();
    return parseType(arrow);
}

/// Reads a type. The lexer has to read ticks as type names; from here on they start strings again.
TypePtr Parser::parseType(ArrowMeaning arrow)
{
    _cursor.lexer().setTickMeaning(TickMeaning::String);
    auto const start = peek().range;
    if (peek().isName() && !isBoundary(peek()))
    {
        auto name = peek().text;
        take();
        auto const isEnd = peek().isFirstOnLine || (arrow == ArrowMeaning::EndsType && at(Token::Arrow));
        if (!isEnd && std::ranges::contains(LaterTypeTokens, peek().kind))
            failNotSupported(std::format("types with {}", describe(peek())));
        return make<TypeExpr>(spanFrom(start), NamedType { .name = std::move(name) });
    }
    if (std::ranges::contains(LaterTypeTokens, peek().kind))
        failNotSupported(std::format("types with {}", describe(peek())));
    else
        failExpected("a type");
    return make<TypeExpr>(spanFrom(_cursor.current().range), ErrorType {});
}

} // namespace endo::frontend::syntax
