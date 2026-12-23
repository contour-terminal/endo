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
    /// The tokens besides names and `(` that a pattern starts with and that a later stage reads.
    constexpr auto LaterPatternStarts = std::array { Token::BracketOpen, Token::BraceOpen };

    /// The tokens that connect patterns and that a later stage reads.
    constexpr auto LaterPatternOperators = std::array { Token::Pipe, Token::ColonColon };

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

/// Reads a pattern, or several with commas between them, which are a tuple.
PatternPtr Parser::parsePattern()
{
    auto const start = peek().range;
    auto first = parseSinglePattern();
    if (!at(Token::Comma))
        return first;

    auto elements = std::vector<PatternPtr> {};
    elements.push_back(std::move(first));
    while (at(Token::Comma))
    {
        take();
        elements.push_back(parseSinglePattern());
    }
    return make<Pattern>(spanFrom(start), TuplePattern { .elements = std::move(elements) });
}

/// Reads a pattern up to a comma.
PatternPtr Parser::parseSinglePattern()
{
    auto pattern = parsePatternPrimary();
    auto const isOperator = std::ranges::contains(LaterPatternOperators, peek().kind) || atWord(Word::As);
    if (isOperator && !peek().isFirstOnLine)
        failNotSupported(std::format("patterns with {}", describe(peek())));
    return pattern;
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
        if (startsLiteral(token))
            return parseLiteralPattern();
        if (token.isName())
            return isCapitalized(token.text) ? parseConstructorPattern() : parseNamePattern();
        if (std::ranges::contains(LaterPatternStarts, token.kind))
            failNotSupported(std::format("patterns with {}", describe(token)));
        else if (token.word != Word::None)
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
    auto const hasArgument = !isBoundary(token)
                             && (token.isName() || startsLiteral(token) || at(Token::RndOpen)
                                 || std::ranges::contains(LaterPatternStarts, token.kind));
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
