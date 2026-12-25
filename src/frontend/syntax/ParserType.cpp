// SPDX-License-Identifier: Apache-2.0
// Types with their conditions, and effects.
#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/syntax/Parser.hpp>
#include <frontend/syntax/Table.hpp>
#include <typedtree/Effects.hpp>

namespace endo::frontend::syntax
{

namespace
{
    /// The words that are the name of a type although they are no names elsewhere.
    constexpr auto TypeKeywords = std::array { Word::Lazy, Word::Seq };

    /// What can follow a type, but needs parentheses around both inside of another type.
    struct TypeRest
    {
        Token kind;            ///< The token.
        Word word;             ///< The word, if the token is one.
        std::string_view what; ///< What it makes of the type.
        std::string_view hint; ///< What to write.
    };

    constexpr auto TypeRests = std::array {
        TypeRest { .kind = Token::Identifier,
                   .word = Word::Where,
                   .what = "a condition",
                   .hint = "write: (i64 where self > 0)" },
        TypeRest { .kind = Token::Arrow,
                   .word = Word::None,
                   .what = "a function type",
                   .hint = "write: (i64 -> str)" },
    };

    /// The tokens that start with the `<` of type arguments.
    constexpr auto ArgumentStarts = std::array { Token::Less, Token::LessRndOpen, Token::NotEqual };

    /// The tokens that can stand behind the first name in parentheses if that is a type.
    constexpr auto TypeFollowers = std::array { Token::RndClose,    Token::Comma, Token::Arrow, Token::Less,
                                                Token::LessRndOpen, Token::Colon, Token::Dot };

    /// The tokens that only an expression starts with.
    constexpr auto ValueStarts = std::array { Token::Number, Token::Minus, Token::Not };
} // namespace

/// Reads the `:` and the type behind it.
/// @param arrow What a `->` behind the type means.
TypePtr Parser::parseTypeAnnotation(ArrowMeaning arrow)
{
    // The token behind the `:` is read when the `:` is taken, and there a tick starts a type name.
    auto const ticks = TickScope { *this, TickMeaning::TypeName };
    take();
    return parseType(arrow);
}

/// The same for a parameter, whose type can have an `own` or `mut` in front.
Parser::PassedType Parser::parsePassedAnnotation()
{
    auto const ticks = TickScope { *this, TickMeaning::TypeName };
    take();
    return parsePassedType(ArrowMeaning::FunctionType);
}

/// Reads the `own` or `mut` in front of the type of a parameter, if there is one.
Passing Parser::parsePassing()
{
    if (isBoundary(peek()))
        return Passing::Look;
    if (peek().word == Word::Mut)
    {
        take();
        return Passing::Change;
    }
    auto const& next = _cursor.next();
    auto const isMark = peek().word == Word::Own && next.word != Word::Where
                        && (next.isName() || next.kind == Token::RndOpen || next.kind == Token::TypeVar);
    if (!isMark)
        return Passing::Look;
    take();
    return Passing::Take;
}

/// Reads a type, and its condition if it has one. A tick has to start a type name.
/// @param arrow What a `->` behind the type means.
TypePtr Parser::parseType(ArrowMeaning arrow)
{
    auto const start = peek().range;
    auto read = parsePassedType(arrow);
    failMisplacedPassing(read.passing, start);
    return std::move(read.type);
}

/// Reports an `own` or `mut` that is not in front of the type of a parameter.
/// @param passing What was read.
/// @param range Where it stands.
void Parser::failMisplacedPassing(Passing passing, SourceRange const& range)
{
    if (passing != Passing::Look && !_failed)
        fail(range,
             std::format("'{}' stands only in front of the type of a parameter",
                         passing == Passing::Take ? "own" : "mut"),
             passing == Passing::Take ? "leave it out: whoever gets a value from a function owns it" : "");
}

/// Reads a type, its condition if it has one, and the word in front of it. In `own A -> B`, the word belongs
/// to the parameter of the function.
/// @param arrow What a `->` behind the type means.
Parser::PassedType Parser::parsePassedType(ArrowMeaning arrow)
{
    auto read = parseUnconditionedType(arrow);
    if (peek().word != Word::Where || isBoundary(peek()))
        return read;
    auto const start = read.type->range;
    auto condition = parseTypeCondition(read.type.get());
    read.type = make<TypeExpr>(
        spanFrom(start), ConditionedType { .base = std::move(read.type), .condition = std::move(condition) });
    return read;
}

/// Reads a type without a condition of its own.
/// @param arrow What a `->` behind the type means.
Parser::PassedType Parser::parseUnconditionedType(ArrowMeaning arrow)
{
    auto const start = peek().range;
    auto first = parseFunctionTypeParameter();
    auto const isFunction = arrow == ArrowMeaning::FunctionType && at(Token::Arrow) && !isBoundary(peek());
    if (isFunction || !first.name.empty())
        return { .passing = Passing::Look, .type = parseFunctionType(start, std::move(first), arrow) };
    return { .passing = first.passing, .type = std::move(first.type) };
}

/// Reads the rest of `a -> b -> c uses effects` behind the first type.
/// @param start Where the type starts.
/// @param first The first type.
/// @param arrow What a `->` means.
TypePtr Parser::parseFunctionType(SourceRange const& start, FunctionTypeParameter first, ArrowMeaning arrow)
{
    auto type = FunctionType { .parameters = {}, .result = nullptr, .uses = std::nullopt };
    auto last = std::move(first);
    while (arrow == ArrowMeaning::FunctionType && at(Token::Arrow) && !isBoundary(peek()))
    {
        take();
        type.parameters.push_back(std::exchange(last, parseFunctionTypeParameter()));
    }
    if (!last.name.empty() && !_failed)
        fail(last.range,
             "only the parameters of a function type can have names",
             "write the type alone, or as in (x: i64) -> str");
    failMisplacedPassing(last.passing, last.range);
    type.result = std::move(last.type);
    // In brackets, the effects may stand on a line of their own.
    if (peek().word == Word::Uses && !isLayoutBoundary(peek()))
        type.uses = parseEffects();
    return make<TypeExpr>(spanFrom(start), std::move(type));
}

/// Reads a type, or `(name: type)`.
FunctionTypeParameter Parser::parseFunctionTypeParameter()
{
    auto const opening = Opening { .text = "(", .range = peek().range };
    auto name = std::string {};
    auto read = PassedType {};
    if (at(Token::RndOpen) && _cursor.ahead(1).isName() && _cursor.ahead(2).kind == Token::Colon)
    {
        auto const scope = LayoutScope { *this, bracketLayout(Semicolon::EndsElement) };
        take();
        name = peek().text;
        take();
        read = parsePassedAnnotation();
        expect(Token::RndClose, "to close", opening);
    }
    else
    {
        read.passing = parsePassing();
        read.type = parseTypePrimary();
    }
    return { .range = spanFrom(opening.range),
             .name = std::move(name),
             .type = std::move(read.type),
             .passing = read.passing };
}

/// Reads a type without arrows.
TypePtr Parser::parseTypePrimary()
{
    auto const nesting = Nesting { *this };
    auto const range = peek().range;
    if (!isBoundary(peek()))
    {
        if (peek().isName() || std::ranges::contains(TypeKeywords, peek().word))
            return parseNamedType();
        if (at(Token::RndOpen))
            return parseParenType();
        if (at(Token::TypeVar))
        {
            auto name = peek().text;
            take();
            return make<TypeExpr>(range, TickType { .name = std::move(name) });
        }
    }
    failExpected("a type", at(Token::BraceOpen) ? "give the record a name: type Point = { x: i64 }" : "");
    return make<TypeExpr>(spanFrom(_cursor.current().range), ErrorType {});
}

/// `i64` or `list<i64>`
TypePtr Parser::parseNamedType()
{
    auto const start = peek().range;
    auto name = parseDottedName();
    if (std::ranges::contains(ArgumentStarts, peek().kind) && !isBoundary(peek()))
        _cursor.splitAngle();
    auto const hasArguments = at(Token::Less) && !isBoundary(peek());
    auto arguments = hasArguments ? parseTypeArguments() : std::vector<TypePtr> {};
    return make<TypeExpr>(spanFrom(start),
                          NamedType { .name = std::move(name), .arguments = std::move(arguments) });
}

/// `<i64, 'n>`
std::vector<TypePtr> Parser::parseTypeArguments()
{
    auto const opening = Opening { .text = "<", .range = peek().range };
    auto const scope = LayoutScope { *this, bracketLayout(Semicolon::EndsElement) };
    auto arguments = std::vector<TypePtr> {};
    do
    {
        take(); // the `<` or `,`
        arguments.push_back(parseTypeArgument());
    } while (at(Token::Comma));

    failInnerType("inside '<…>'");
    if (!_failed)
        _cursor.splitAngle();
    expect(Token::Greater, "to close", opening);
    return arguments;
}

/// Fails if the type that has been read goes on with something that needs parentheses where it stands.
/// @param place Where it stands.
void Parser::failInnerType(std::string_view place)
{
    auto const* const rest = findRowIf(TypeRests, [this](TypeRest const& row) {
        return row.kind == peek().kind && row.word == peek().word;
    });
    if (rest != nullptr && !isBoundary(peek()))
        fail(peek().range,
             std::format("{} {} needs parentheses", rest->what, place),
             std::string { rest->hint });
}

/// Reads a type, a number, or an expression in parentheses.
TypePtr Parser::parseTypeArgument()
{
    auto const start = peek().range;
    auto value = ExprPtr {};
    if (at(Token::Number))
        value = parseNumber();
    else if (startsValueArgument())
        value = parseParen();
    else
        return parseTypePrimary();
    return make<TypeExpr>(spanFrom(start), ValueArgument { .value = std::move(value) });
}

/// @return Whether an expression in parentheses starts at the current token, and not a type. The first
///         name and what follows it tell.
bool Parser::startsValueArgument()
{
    if (!at(Token::RndOpen))
        return false;
    auto distance = std::size_t { 1 };
    while (distance < MaxDepth && _cursor.ahead(distance).kind == Token::RndOpen)
        ++distance;
    auto const& first = _cursor.ahead(distance);
    if (std::ranges::contains(ValueStarts, first.kind))
        return true;
    if (!first.isName() && first.kind != Token::TypeVar)
        return false;
    // Looking further ahead can move the tokens that have been read.
    auto const isField = first.isName() && !isCapitalized(first.text);
    // In front of both a type and a value there can be the names of modules.
    while (!isField && distance < MaxDepth && _cursor.ahead(distance + 1).kind == Token::Dot
           && _cursor.ahead(distance + 2).isName())
        distance += 2;
    auto const& follower = _cursor.ahead(distance + 1);
    if (follower.kind == Token::Dot)
        return isField;
    return follower.word != Word::Where && follower.kind != Token::EndOfInput
           && !std::ranges::contains(TypeFollowers, follower.kind);
}

/// `()`, `(a, b)` or `(type)`
TypePtr Parser::parseParenType()
{
    auto const opening = Opening { .text = "(", .range = peek().range };
    auto const scope = LayoutScope { *this, bracketLayout(Semicolon::EndsElement) };
    take();
    if (at(Token::RndClose))
    {
        take();
        return make<TypeExpr>(spanFrom(opening.range), UnitType {});
    }

    auto type = parseType();
    if (!at(Token::Comma))
    {
        expect(Token::RndClose, "to close", opening);
        if (auto* const function = std::get_if<FunctionType>(&type->node))
            function->parentheses = Parentheses::Around;
        return type;
    }
    auto elements = std::vector<TypePtr> {};
    elements.push_back(std::move(type));
    while (at(Token::Comma))
    {
        take();
        elements.push_back(parseType());
    }
    expect(Token::RndClose, "to close", opening);
    return make<TypeExpr>(spanFrom(opening.range), TupleType { .elements = std::move(elements) });
}

/// Reads the condition of a type or clause. It goes on as far as it can; there is no `<-` in it.
ExprPtr Parser::parseCondition()
{
    // A `_` in it has nothing to do with the expression around the type.
    auto const outside = std::exchange(_placeholders, {});
    auto layout = headLayout(Place::Anywhere);
    if (layout.terminator != Terminator::Clause && layout.terminator != Terminator::Because)
        layout.terminator = Terminator::Condition;
    auto const scope = LayoutScope { *this, layout };
    auto condition = parseOperators(Precedence::Pipe);
    _placeholders = outside;
    return condition;
}

/// Reads the `where` behind a type and the condition behind that.
/// @param type The type; null for a record or union that is being declared.
ExprPtr Parser::parseTypeCondition(TypeExpr const* type)
{
    take();
    auto condition = parseCondition();
    if (!startsClause(peek()))
        return condition;
    // On a line of its own, `uses` belongs to the definition if there is one around the type.
    auto const isDefinition = peek().isFirstOnLine && _layout.terminator == Terminator::Clause;
    auto const isFunction = type != nullptr && std::holds_alternative<FunctionType>(type->node);
    if (peek().word == Word::Where)
        fail(peek().range,
             "there is already a condition in front of this 'where'",
             "join conditions with '&&'");
    else if (peek().word == Word::Uses && isFunction && !isDefinition)
        failClause(ClausePlace::BehindCondition);
    return condition;
}

/// The `10` of `shared 10`, if there is one.
/// @param effect The name in front of it.
std::optional<uint32_t> Parser::parseLevel(std::string_view effect)
{
    constexpr auto WithLevel = std::string_view { "shared" };
    if (!at(Token::Number) || isBoundary(peek()))
        return std::nullopt;
    auto const range = peek().range;
    auto const text = std::string { peek().text };
    take();
    if (effect != WithLevel)
        fail(range, "only 'shared' has a number behind it", "separate effects with ','");
    auto level = uint32_t { 0 };
    auto const [end, error] = std::from_chars(text.data(), text.data() + text.size(), level);
    if (error != std::errc {} || end != text.data() + text.size()
        || level > typedtree::EffectSet::HighestLevel)
        fail(range, "the level of a lock is a whole number from 0 to 4294967294", "");
    return level;
}

/// `uses fs.read, net` or `uses none`
EffectList Parser::parseEffects()
{
    constexpr auto NoEffects = std::string_view { "none" };
    auto const start = peek().range;
    auto uses = EffectList { .range = start, .effects = {} };
    auto hasNone = false;
    do
    {
        take(); // the `uses` or `,`
        auto const range = peek().range;
        if (!peek().isName() || isBoundary(peek()))
            failExpected("an effect such as 'fs.read', or 'none'");
        auto name = parseDottedName();
        hasNone = hasNone || name == NoEffects;
        if (hasNone && (at(Token::Comma) || !uses.effects.empty()))
            fail(range, "'none' stands alone", "remove it, or the other effects");
        if (name != NoEffects)
        {
            auto const level = parseLevel(name);
            uses.effects.push_back({ .range = spanFrom(range), .name = std::move(name), .level = level });
        }
    } while (at(Token::Comma));
    uses.range = spanFrom(start);
    return uses;
}

} // namespace endo::frontend::syntax
