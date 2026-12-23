// SPDX-License-Identifier: Apache-2.0
// Declarations.
#include <algorithm>
#include <array>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/syntax/Parser.hpp>
#include <frontend/syntax/Table.hpp>

namespace endo::frontend::syntax
{

namespace
{
    /// Whether a kind of statement can stand in a module.
    template <typename Node>
    inline constexpr bool IsModuleMember =
        std::is_same_v<Node, Let> || std::is_same_v<Node, PropertyDecl> || std::is_same_v<Node, TypeDecl>
        || std::is_same_v<Node, ModuleDecl> || std::is_same_v<Node, ImportStmt>
        || std::is_same_v<Node, OpenStmt> || std::is_same_v<Node, ErrorStmt>;
} // namespace

/// How the word that starts a declaration is read, and what has to follow it.
struct Parser::DeclarationRule
{
    Word word;               ///< The word.
    Follower follower;       ///< What has to follow; else the word is an ordinary name.
    Item (Parser::*parse)(); ///< Reads the declaration.
};

/// A word that starts no statement of its own in a file.
struct Parser::MisplacedWord
{
    Word word;                ///< The word.
    Follower follower;        ///< What has to follow; else the word is an ordinary name.
    std::string_view message; ///< What is wrong.
    std::string_view hint;    ///< What to do.
};

/// @return How the declaration at the current token is read, or null if there is none. Those that start
///         with `let` are not in the table.
Parser::DeclarationRule const* Parser::findDeclaration()
{
    static constexpr auto Rules = std::array {
        DeclarationRule {
            .word = Word::Type, .follower = Follower::Anything, .parse = &Parser::parseTypeDecl },
        DeclarationRule {
            .word = Word::Import, .follower = Follower::CapitalizedName, .parse = &Parser::parseImport },
        DeclarationRule {
            .word = Word::Open, .follower = Follower::CapitalizedName, .parse = &Parser::parseOpen },
        DeclarationRule {
            .word = Word::Module, .follower = Follower::CapitalizedName, .parse = &Parser::parseModuleDecl },
        DeclarationRule {
            .word = Word::Assert, .follower = Follower::Operand, .parse = &Parser::parseAssert },
        DeclarationRule {
            .word = Word::Assume, .follower = Follower::Operand, .parse = &Parser::parseAssume },
    };

    auto const* const rule = findRow(Rules, peek().word, &DeclarationRule::word);
    return rule != nullptr && isFollowedBy(rule->follower) ? rule : nullptr;
}

/// @return Whether something stands behind the current token on the same line.
bool Parser::isFollowedBy(Follower follower)
{
    if (follower == Follower::Anything)
        return true;
    auto const& next = _cursor.next();
    if (follower == Follower::Operand)
        return startsOperand(next);
    return next.isName() && !next.isFirstOnLine && (follower == Follower::Name || isCapitalized(next.text));
}

/// Fails if the current token starts something that cannot stand where a statement starts.
void Parser::inspectStatementStart()
{
    static constexpr auto Words = std::array {
        MisplacedWord { .word = Word::Export,
                        .follower = Follower::Name,
                        .message = "'export' is not available in files",
                        .hint = "write: let export NAME = value" },
        MisplacedWord { .word = Word::Uses,
                        .follower = Follower::Name,
                        .message = "the 'uses' line of a script stands before its first statement, in the "
                                   "first column",
                        .hint = "in a function, it stands in front of the '='" },
        MisplacedWord { .word = Word::Requires,
                        .follower = Follower::Operand,
                        .message = "'requires' stands between the head of a function and its '='",
                        .hint = "inside of a function, write: assert condition" },
        MisplacedWord { .word = Word::Ensures,
                        .follower = Follower::Operand,
                        .message = "'ensures' stands between the head of a function and its '='",
                        .hint = "inside of a function, write: assert condition" },
        MisplacedWord { .word = Word::Invariant,
                        .follower = Follower::Operand,
                        .message = "'invariant' stands at the start of the body of a loop",
                        .hint = "elsewhere, write: assert condition" },
        MisplacedWord { .word = Word::Decreases,
                        .follower = Follower::Operand,
                        .message = "'decreases' stands in front of the '=' of a function, or at the start of "
                                   "the body of a loop",
                        .hint = {} },
    };

    auto const* const misplaced = findRow(Words, peek().word, &MisplacedWord::word);
    if (misplaced != nullptr && isFollowedBy(misplaced->follower))
        fail(peek().range, std::string { misplaced->message }, std::string { misplaced->hint });
}

Parser::Item Parser::parseDeclaration(DeclarationRule const& rule)
{
    return (this->*rule.parse)();
}

/// `import Name`
Parser::Item Parser::parseImport()
{
    auto const start = peek().range;
    take();
    auto module = parseModuleName();
    return itemOf(make<Stmt>(spanFrom(start), ImportStmt { .module = std::move(module) }));
}

/// `open Name` or `open Name with (a, b)`
Parser::Item Parser::parseOpen()
{
    auto const start = peek().range;
    take();
    auto statement = OpenStmt { .module = parseModuleName(), .names = {} };
    if (peek().word == Word::With && !isBoundary(peek()))
    {
        take();
        auto const opening = Opening { .text = "(", .range = peek().range };
        if (!at(Token::RndOpen))
            failExpected("names in parentheses", "write: open Math with (square, cube)");
        auto const scope = LayoutScope { *this, bracketLayout(Semicolon::EndsElement) };
        do
        {
            take(); // the `(` or `,`
            statement.names.push_back(parseIdentifier("a name"));
        } while (at(Token::Comma));
        expect(Token::RndClose, "to close", opening);
    }
    return itemOf(make<Stmt>(spanFrom(start), std::move(statement)));
}

/// `module Name =` and definitions below it
Parser::Item Parser::parseModuleDecl()
{
    auto const nesting = Nesting { *this };
    auto const opening = Opening { .text = "module", .range = peek().range };
    take();
    auto name = parseIdentifier("the name of the module");
    expect(Token::Equal, "after the name in", opening);
    auto body = parseBody("=", opening);
    failOtherStatements(*body);
    return itemOf(
        make<Stmt>(spanFrom(opening.range), ModuleDecl { .name = std::move(name), .body = std::move(body) }));
}

/// Fails if something else than a definition stands in a module.
/// @param body What stands in it.
void Parser::failOtherStatements(Expr const& body)
{
    constexpr auto IsDefinition = [](StmtPtr const& statement) {
        return std::visit([]<typename Node>(Node const& /*node*/) { return IsModuleMember<Node>; },
                          statement->node);
    };
    auto const* const block = std::get_if<Block>(&body.node);
    auto range = std::optional { body.range };
    if (block != nullptr)
    {
        auto const other = std::ranges::find_if_not(block->statements, IsDefinition);
        range = other != block->statements.end() ? std::optional { (*other)->range } : std::nullopt;
    }
    if (range)
        fail(*range, "a module contains only definitions", "give the value a name with 'let'");
}

/// `assert condition`
Parser::Item Parser::parseAssert()
{
    auto const start = peek().range;
    take();
    auto condition = parseOperators(Precedence::Pipe);
    return itemOf(make<Stmt>(spanFrom(start), Assert { .condition = std::move(condition) }));
}

/// `assume condition because "reason"`
Parser::Item Parser::parseAssume()
{
    static constexpr auto Hint = std::string_view { "write: assume condition because \"reason\"" };
    auto const opening = Opening { .text = "assume", .range = peek().range };
    take();
    auto condition = ExprPtr {};
    {
        auto layout = _layout;
        layout.terminator = Terminator::Because;
        auto const scope = LayoutScope { *this, layout };
        condition = parseOperators(Precedence::Pipe);
    }
    expectWord(Word::Because, "because", "after the condition of", opening, Hint);
    if (!at(Token::String) && !at(Token::DblQuoteStart))
        failExpected("a reason in quotes after 'because'", Hint);
    auto reason = parsePrimary();
    return itemOf(make<Stmt>(spanFrom(opening.range),
                             Assume { .condition = std::move(condition), .reason = std::move(reason) }));
}

/// Reads the name of a module, which can have several parts.
Identifier Parser::parseModuleName()
{
    auto const start = peek().range;
    auto name = parseDottedName();
    return { .range = spanFrom(start), .name = std::move(name) };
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
