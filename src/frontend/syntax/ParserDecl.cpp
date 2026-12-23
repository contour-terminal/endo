// SPDX-License-Identifier: Apache-2.0
// Declarations.
#include <algorithm>
#include <array>
#include <format>
#include <string_view>
#include <utility>

#include <frontend/syntax/Parser.hpp>
#include <frontend/syntax/Table.hpp>

namespace endo::frontend::syntax
{

namespace
{
    /// What has to follow a word on the same line so that it starts a declaration.
    enum class Follower : uint8_t
    {
        Anything, ///< The word is always one; also a line break can follow.
        Name,
        CapitalizedName,
    };
} // namespace

/// How the word that starts a declaration is read, and what has to follow it.
struct Parser::DeclarationRule
{
    Word word;               ///< The word.
    Follower follower;       ///< What has to follow; else the word is an ordinary name.
    Item (Parser::*parse)(); ///< Reads the declaration.
};

/// @return How the declaration at the current token is read, or null if there is none. Those that start
///         with `let` are not in the table.
Parser::DeclarationRule const* Parser::findDeclaration()
{
    static constexpr auto Rules = std::array {
        DeclarationRule {
            .word = Word::Type, .follower = Follower::Anything, .parse = &Parser::parseTypeDecl },
        DeclarationRule { .word = Word::Import,
                          .follower = Follower::CapitalizedName,
                          .parse = &Parser::parseUnsupportedDeclaration },
        DeclarationRule { .word = Word::Open,
                          .follower = Follower::CapitalizedName,
                          .parse = &Parser::parseUnsupportedDeclaration },
        DeclarationRule { .word = Word::Module,
                          .follower = Follower::CapitalizedName,
                          .parse = &Parser::parseUnsupportedDeclaration },
        DeclarationRule {
            .word = Word::Export, .follower = Follower::Name, .parse = &Parser::parseUnsupportedDeclaration },
        DeclarationRule {
            .word = Word::Uses, .follower = Follower::Name, .parse = &Parser::parseUnsupportedDeclaration },
    };

    auto const* const rule = findRow(Rules, peek().word, &DeclarationRule::word);
    if (rule == nullptr || rule->follower == Follower::Anything)
        return rule;
    auto const& next = _cursor.next();
    auto const isDeclaration = next.isName() && !next.isFirstOnLine
                               && (rule->follower == Follower::Name || isCapitalized(next.text));
    return isDeclaration ? rule : nullptr;
}

Parser::Item Parser::parseDeclaration(DeclarationRule const& rule)
{
    return (this->*rule.parse)();
}

Parser::Item Parser::parseUnsupportedDeclaration()
{
    failNotSupported(std::format("declarations with {}", describe(peek())));
    return itemOf(make<Stmt>(spanFrom(peek().range), ErrorStmt {}));
}

/// Reads a name.
/// @param what What is expected, such as `the name of the type`.
Identifier Parser::parseIdentifier(std::string_view what)
{
    if (!peek().isName() || isBoundary(peek()))
        failExpected(what);
    auto identifier = Identifier { .range = peek().range, .name = peek().text };
    take();
    return identifier;
}

/// `type Name<'a> = … where condition`
Parser::Item Parser::parseTypeDecl()
{
    auto const ticks = TickScope { *this, TickMeaning::TypeName };
    auto const opening = Opening { .text = "type", .range = peek().range };
    take();
    auto declaration = TypeDecl {
        .name = parseIdentifier("the name of the type"), .parameters = {}, .definition = {}, .condition = {}
    };
    if (at(Token::Less) && !isBoundary(peek()))
        declaration.parameters = parseTypeParameters();
    expect(Token::Equal, "after the name in", opening);

    if (at(Token::Pipe) && continuesConstruct(peek()))
        declaration.definition = parseUnionDecl();
    else if (at(Token::BraceOpen) && !isBoundary(peek()))
        declaration.definition = parseRecordDecl();
    else
        declaration.definition = parseAliasDecl();
    if (peek().word == Word::Where && !isBoundary(peek()))
    {
        take();
        declaration.condition = parseCondition();
    }
    if (auto const* const alias = std::get_if<AliasDecl>(&declaration.definition);
        alias != nullptr && !declaration.condition)
        fail(alias->type->range,
             "an alias needs a condition",
             std::format("write: type {} = … where self > 0, or use the other type itself",
                         declaration.name.name));
    return itemOf(make<Stmt>(spanFrom(opening.range), std::move(declaration)));
}

/// `<'a, 'n: bigint>`
std::vector<TypeParameter> Parser::parseTypeParameters()
{
    auto const opening = Opening { .text = "<", .range = peek().range };
    auto const scope = LayoutScope { *this, bracketLayout(Semicolon::EndsElement) };
    auto parameters = std::vector<TypeParameter> {};
    do
    {
        take(); // the `<` or `,`
        auto const start = peek().range;
        if (!at(Token::TypeVar))
            failExpected("a type parameter such as 'a");
        auto name = peek().text;
        take();
        auto type = at(Token::Colon) ? parseTypeAnnotation() : TypePtr {};
        parameters.push_back({ .range = spanFrom(start), .name = std::move(name), .type = std::move(type) });
    } while (at(Token::Comma));
    if (!_failed)
        _cursor.splitAngle();
    expect(Token::Greater, "to close", opening);
    return parameters;
}

/// `{ x: i64; y: i64 }`
RecordDecl Parser::parseRecordDecl()
{
    auto const opening = Opening { .text = "{", .range = peek().range };
    auto const outside = LayoutScope { *this, bracketLayout(Semicolon::EndsElement) };
    take();
    auto record = RecordDecl {};
    {
        auto const scope = LayoutScope { *this, fieldLayout(Semicolon::EndsElement) };
        while (!at(Token::BraceClose) && !_failed)
        {
            _layout.anchor = peek().serial;
            auto const start = peek().range;
            if (!at(Token::Identifier))
                failExpected("the name of a field");
            auto name = peek().text;
            take();
            if (!at(Token::Colon))
                failExpected("':' and a type after the name of a field");
            auto type = parseTypeAnnotation();
            record.fields.push_back(
                { .range = spanFrom(start), .name = std::move(name), .type = std::move(type) });
            if (!endField())
                break;
        }
    }
    if (record.fields.empty())
        failExpected("the name of a field");
    expect(Token::BraceClose,
           "to close",
           opening,
           at(Token::Comma) ? "the fields of a record are separated by ';'" : "write a field as name: type");
    return record;
}

/// `| Circle of radius: f64 | Empty`
UnionDecl Parser::parseUnionDecl()
{
    auto declaration = UnionDecl {};
    while (at(Token::Pipe) && continuesConstruct(peek()))
    {
        auto const start = peek().range;
        take();
        auto name = parseIdentifier("the name of a case");
        if (!isCapitalized(name.name))
            fail(name.range,
                 "the name of a case starts with a capital letter",
                 "otherwise a pattern with it would name a value");
        auto parts = std::vector<FieldDecl> {};
        if (peek().word == Word::Of && !isBoundary(peek()))
            parts = parseCaseParts();
        declaration.cases.push_back(
            { .range = spanFrom(start), .name = std::move(name), .parts = std::move(parts) });
    }
    return declaration;
}

/// `of width: f64 * height: f64`
std::vector<FieldDecl> Parser::parseCaseParts()
{
    auto parts = std::vector<FieldDecl> {};
    do
    {
        take(); // the `of` or `*`
        auto const start = peek().range;
        auto const isNamed = peek().isName() && !isBoundary(peek()) && _cursor.next().kind == Token::Colon;
        auto name = std::string {};
        if (isNamed)
        {
            name = peek().text;
            take();
            take();
        }
        auto type = parseTypePrimary();
        parts.push_back({ .range = spanFrom(start), .name = std::move(name), .type = std::move(type) });
        if (isNamed == parts.front().name.empty())
            fail(start, "either all parts of a case have names, or none has");
    } while (at(Token::Star) && !isBoundary(peek()));
    // A `where` on a line of its own is about the whole union.
    if (!peek().isFirstOnLine)
        failInnerType("in a case");
    return parts;
}

/// Reads another type, without its condition.
AliasDecl Parser::parseAliasDecl()
{
    auto const start = peek().range;
    auto type = parseUnconditionedType();
    if ((at(Token::Pipe) && continuesConstruct(peek())) || atWord(Word::Of))
        fail(start, "each case of a union starts with a '|'", "write: type Color = | Red | Green");
    return { .type = std::move(type) };
}

} // namespace endo::frontend::syntax
