// SPDX-License-Identifier: Apache-2.0
// Statements, blocks and definitions.
#include <algorithm>
#include <array>
#include <format>
#include <optional>
#include <utility>

#include <frontend/syntax/Parser.hpp>
#include <frontend/syntax/Table.hpp>

namespace endo::frontend::syntax
{

namespace
{
    /// A word that can stand between `let` and the name.
    struct LetModifier
    {
        Word word;                          ///< The word.
        std::optional<LetKind> kind;        ///< The kind it chooses, if it does.
        std::optional<Recursion> recursion; ///< The recursion it chooses, if it does.
    };

    constexpr auto LetModifiers = std::array {
        LetModifier { .word = Word::Mut, .kind = LetKind::Mutable, .recursion = std::nullopt },
        LetModifier { .word = Word::Use, .kind = LetKind::Use, .recursion = std::nullopt },
        LetModifier { .word = Word::Manual, .kind = LetKind::Manual, .recursion = std::nullopt },
        LetModifier { .word = Word::Rec, .kind = std::nullopt, .recursion = Recursion::Recursive },
    };

    /// The words between `let` and the name that a later stage of the parser reads.
    constexpr auto DeclarationModifiers =
        std::array { Word::Export, Word::Global, Word::Passthrough, Word::Private };

    /// What has to follow a word so that it starts a declaration.
    enum class Follower : uint8_t
    {
        Anything,
        Name,
        CapitalizedName,
    };

    /// A word that starts a declaration.
    struct DeclarationStart
    {
        Word word;         ///< The word.
        Follower follower; ///< What has to follow on the same line; else the word is an ordinary name.
    };

    constexpr auto DeclarationStarts = std::array {
        DeclarationStart { .word = Word::Type, .follower = Follower::Anything },
        DeclarationStart { .word = Word::Import, .follower = Follower::CapitalizedName },
        DeclarationStart { .word = Word::Open, .follower = Follower::CapitalizedName },
        DeclarationStart { .word = Word::Module, .follower = Follower::CapitalizedName },
        DeclarationStart { .word = Word::Export, .follower = Follower::Name },
        DeclarationStart { .word = Word::Uses, .follower = Follower::Name },
    };

    /// The tokens behind a name that make it the start of a longer pattern.
    constexpr auto PatternOperators = std::array { Token::Comma, Token::ColonColon, Token::Pipe };

    /// The words that start a clause between the head and the body of a function.
    constexpr auto ClauseWords = std::array { Word::Uses, Word::Requires, Word::Ensures, Word::Decreases };

    /// The tokens besides names that a parameter starts with.
    constexpr auto ParameterStarts =
        std::array { Token::RndOpen, Token::Ellipsis, Token::BraceOpen, Token::BracketOpen };
} // namespace

/// How the word that starts a statement is read.
struct Parser::StatementRule
{
    Word word;               ///< The word.
    Item (Parser::*parse)(); ///< Reads the statement.
};

/// Takes the `;` behind a statement at the top level and fails if the next one does not start there.
void Parser::endStatement()
{
    auto isSeparated = false;
    while (at(Token::Semicolon))
    {
        take();
        isSeparated = true;
    }
    auto const& token = peek();
    auto const isMisplacedOperator =
        token.isFirstOnLine && findOperator(token) != nullptr && !token.startsStatement();
    if (at(Token::EndOfInput) || (isSeparated && !token.isFirstOnLine)
        || (token.isFirstOnLine && token.layoutColumn == _layout.column && !isMisplacedOperator))
        return;
    if (isMisplacedOperator)
        fail(token.range,
             std::format("a line that starts with {} in this column continues nothing", describe(token)),
             "indent it to continue the line above");
    else if (!token.isFirstOnLine || !token.startsStatement())
        failExpected("the end of the statement");
    else
        fail(token.range,
             "the indentation of this line matches no statement above it",
             "start it in the same column as the statement it belongs to, or further right to continue the "
             "line above");
}

/// Reads a statement or expression, at the top level or in a block.
Parser::Item Parser::parseItem()
{
    static constexpr auto Rules = std::array {
        StatementRule { .word = Word::Let, .parse = &Parser::parseLetItem },
        StatementRule { .word = Word::While, .parse = &Parser::parseWhile },
        StatementRule { .word = Word::For, .parse = &Parser::parseFor },
        StatementRule { .word = Word::Break, .parse = &Parser::parseBreak },
        StatementRule { .word = Word::Continue, .parse = &Parser::parseContinue },
        StatementRule { .word = Word::Yield, .parse = &Parser::parseYield },
    };

    _layout.anchor = peek().serial;
    // A statement that begins a line is the first body on it, so that the lines below it mean the same as
    // when it stands behind a `=`.
    if (peek().isFirstOnLine)
        _layout.operators.line = peek().serial;
    auto const* const rule = findRow(Rules, peek().word, &StatementRule::word);
    if (rule != nullptr)
        return (this->*rule->parse)();
    if (startsDeclaration())
        return parseDeclaration();
    return itemOf(parseExpr());
}

Parser::Item Parser::itemOf(ExprPtr expr)
{
    auto const range = expr->range;
    return { .expr = std::move(expr), .stmt = nullptr, .range = range };
}

Parser::Item Parser::itemOf(StmtPtr stmt)
{
    auto const range = stmt->range;
    return { .expr = nullptr, .stmt = std::move(stmt), .range = range };
}

/// Moves to the next statement of a block.
/// @return Whether there is one.
bool Parser::hasNextStatement(BlockStyle style)
{
    auto isSeparated = false;
    while (at(Token::Semicolon)
           && (style == BlockStyle::Braces || _layout.semicolon == Semicolon::EndsStatement))
    {
        take();
        isSeparated = true;
    }

    auto const& token = peek();
    if (at(Token::EndOfInput) || !token.startsStatement())
        return false;
    if (!token.isFirstOnLine)
        return isSeparated;
    if (token.startsDefinition())
        return false;
    if (style == BlockStyle::Braces)
        return isSeparated || isBoundary(token);
    if (token.layoutColumn > _layout.column)
        fail(token.range,
             "this line is indented further than the statement above it, which cannot go on here",
             "start it in the same column");
    return token.layoutColumn == _layout.column;
}

/// Reads the rest of a block whose first statement has been read. The layout is that of the block.
/// @return The block, or just the expression if a block without braces has nothing else.
ExprPtr Parser::parseBlock(BlockStyle style, Item first)
{
    if (!hasNextStatement(style))
        return toExpression(std::move(first), style);

    auto const start = first.range;
    auto statements = std::vector<StmtPtr> {};
    statements.push_back(toStatement(std::move(first)));
    do
        statements.push_back(toStatement(parseItem()));
    while (hasNextStatement(style));
    return make<Expr>(spanFrom(start), Block { .style = style, .statements = std::move(statements) });
}

/// Reads what belongs to a token such as `=`, `then` or `->`: a statement on the same line, or a block
/// on the lines below, which is indented.
/// @param opener The token, as written. It has been taken.
/// @param opening The construct that it is part of.
/// @param role What the body is to the construct.
ExprPtr Parser::parseBody(std::string_view opener, Opening const& opening, BodyRole role)
{
    if (_failed)
        return errorExpr();

    auto const& token = peek();
    if (token.isFirstOnLine || at(Token::EndOfInput))
    {
        auto const leastColumn = _layout.blockColumn + (role == BodyRole::Scope ? 0 : 1);
        if (at(Token::EndOfInput) || token.layoutColumn < leastColumn)
        {
            failMissingBody(opener, opening);
            return errorExpr();
        }
        if (token.layoutColumn == _layout.blockColumn)
            return toExpression(parseItem(), BlockStyle::Layout);
        auto layout = blockLayout();
        if (role == BodyRole::Scope)
            layout.operators = _layout.operators;
        auto const scope = LayoutScope { *this, layout };
        return parseBlock(BlockStyle::Layout, parseItem());
    }

    auto layout = bodyLayout(role);
    // `= let x = 1` can go on below the `let`. Everything else on the same line is one statement, and
    // the lines below continue it if they are indented.
    if (token.word == Word::Let)
    {
        layout.column = token.layoutColumn;
        layout.exprColumn = token.layoutColumn;
        auto const scope = LayoutScope { *this, layout };
        return parseBlock(BlockStyle::Layout, parseItem());
    }
    auto const scope = LayoutScope { *this, layout };
    return toExpression(parseItem(), BlockStyle::Layout);
}

/// `let …`, with `in` an expression.
Parser::Item Parser::parseLetItem()
{
    auto const nesting = Nesting { *this };
    auto const opening = Opening { .text = "let", .range = peek().range };
    auto definition = parseLet();
    if (!atWord(Word::In))
        return itemOf(std::move(definition));
    take();
    auto body = parseBody("in", opening, BodyRole::Scope);
    return itemOf(make<Expr>(spanFrom(opening.range),
                             LetIn { .definition = std::move(definition), .body = std::move(body) }));
}

StmtPtr Parser::parseLet()
{
    auto const opening = Opening { .text = "let", .range = peek().range };
    take();

    auto let = Let { .kind = LetKind::Plain, .recursion = Recursion::None, .bindings = {} };
    parseLetModifiers(let);
    let.bindings.push_back(parseBinding(opening));
    while (atWord(Word::And))
    {
        take();
        let.bindings.push_back(parseBinding(opening));
    }
    return make<Stmt>(spanFrom(opening.range), std::move(let));
}

/// Reads the words between `let` and the name.
void Parser::parseLetModifiers(Let& let)
{
    auto const findModifier = [this] {
        return findRow(LetModifiers, peek().word, &LetModifier::word);
    };
    auto const* modifier = findModifier();
    while (modifier != nullptr)
    {
        auto const isRepeated =
            modifier->kind ? let.kind != LetKind::Plain : let.recursion != Recursion::None;
        if (isRepeated)
            fail(peek().range,
                 std::format("{} cannot follow the words before it", describe(peek())),
                 "write one of 'mut', 'use' and 'manual', and 'rec' once");
        let.kind = modifier->kind.value_or(let.kind);
        let.recursion = modifier->recursion.value_or(let.recursion);
        take();
        modifier = findModifier();
    }
    if (std::ranges::contains(DeclarationModifiers, peek().word)
        && (!peek().isName() || _cursor.next().kind == Token::Identifier))
        failNotSupported(std::format("definitions with {}", describe(peek())));
}

/// `target parameters: type = body`
Binding Parser::parseBinding(Opening const& opening)
{
    auto const start = peek().range;
    // Behind `let` also a capitalized name is defined, not matched.
    auto const isName = peek().isName() && !isBoundary(peek())
                        && !std::ranges::contains(PatternOperators, _cursor.next().kind)
                        && _cursor.next().word != Word::As;
    auto target = isName ? parseNamePattern() : parsePattern();
    auto const isNamed = std::holds_alternative<NamePattern>(target->node);
    auto parameters = isNamed ? parseParameters() : std::vector<Parameter> {};
    auto type = at(Token::Colon) ? parseTypeAnnotation() : TypePtr {};
    if (startsClause())
        parseClauses();
    if (isNamed && atWord(Word::With))
        failNotSupported("properties");
    expect(Token::Equal, "after the name in", opening);
    auto body = parseBody("=", opening, BodyRole::Value);
    return { .range = spanFrom(start),
             .target = std::move(target),
             .parameters = std::move(parameters),
             .type = std::move(type),
             .body = std::move(body) };
}

Parser::Item Parser::parseWhile()
{
    static constexpr auto Head =
        HeadRule { .closer = Word::Do, .text = "'do'", .relation = "after the condition of", .hint = {} };
    auto const nesting = Nesting { *this };
    auto const opening = Opening { .text = "while", .range = peek().range };
    take();
    auto condition = parseHead(Head, opening);
    auto body = parseBody("do", opening);
    failOperatorBehindLoop(opening);
    return itemOf(make<Stmt>(spanFrom(opening.range),
                             While { .condition = std::move(condition), .body = std::move(body) }));
}

Parser::Item Parser::parseFor()
{
    static constexpr auto Head =
        HeadRule { .closer = Word::Do, .text = "'do'", .relation = "after the list in", .hint = {} };
    auto const nesting = Nesting { *this };
    auto const opening = Opening { .text = "for", .range = peek().range };
    take();
    auto pattern = parsePattern();
    expectWord(Word::In, "in", "after the name in", opening);
    auto source = parseHead(Head, opening);
    auto body = parseBody("do", opening);
    failOperatorBehindLoop(opening);
    return itemOf(make<Stmt>(
        spanFrom(opening.range),
        For { .pattern = std::move(pattern), .source = std::move(source), .body = std::move(body) }));
}

Parser::Item Parser::parseBreak()
{
    auto const start = peek().range;
    take();
    return itemOf(make<Stmt>(start, Break {}));
}

Parser::Item Parser::parseContinue()
{
    auto const start = peek().range;
    take();
    return itemOf(make<Stmt>(start, Continue {}));
}

Parser::Item Parser::parseYield()
{
    auto const start = peek().range;
    take();
    auto const isSequence = at(Token::Not) && !peek().hasSpaceBefore;
    if (isSequence)
        take();
    auto value = parseExpr();
    return itemOf(make<Stmt>(
        spanFrom(start),
        Yield { .kind = isSequence ? YieldKind::Sequence : YieldKind::Element, .value = std::move(value) }));
}

/// Reads parameters until something else follows.
std::vector<Parameter> Parser::parseParameters()
{
    auto parameters = std::vector<Parameter> {};
    while ((peek().isName() || std::ranges::contains(ParameterStarts, peek().kind)) && !isBoundary(peek())
           && !startsClause())
        parameters.push_back(parseParameter());
    return parameters;
}

/// `x`, `_`, `()`, `(x: type)`, `(a, b)` or `...xs`
Parameter Parser::parseParameter()
{
    auto const start = peek().range;
    auto const kind = at(Token::Ellipsis) ? ParameterKind::Variadic : ParameterKind::Single;
    if (kind == ParameterKind::Variadic)
        take();
    if (at(Token::RndOpen))
    {
        auto [pattern, type] = parseParenPattern(Annotation::Allowed);
        return {
            .range = spanFrom(start), .kind = kind, .pattern = std::move(pattern), .type = std::move(type)
        };
    }
    auto pattern = parsePatternPrimary();
    return { .range = spanFrom(start), .kind = kind, .pattern = std::move(pattern), .type = nullptr };
}

/// @return Whether a declaration other than `let` starts at the current token.
bool Parser::startsDeclaration()
{
    auto const& token = peek();
    auto const* const start = findRow(DeclarationStarts, token.word, &DeclarationStart::word);
    if (start == nullptr)
        return false;
    if (start->follower == Follower::Anything)
        return true;
    auto const& next = _cursor.next();
    return next.isName() && !next.isFirstOnLine
           && (start->follower == Follower::Name || (next.text.front() >= 'A' && next.text.front() <= 'Z'));
}

Parser::Item Parser::parseDeclaration()
{
    failNotSupported(std::format("declarations with {}", describe(peek())));
    return itemOf(make<Stmt>(spanFrom(peek().range), ErrorStmt {}));
}

/// @return Whether a clause such as `requires` starts at the current token.
bool Parser::startsClause() const noexcept
{
    return peek().isFirstOnLine && std::ranges::contains(ClauseWords, peek().word) && !isBoundary(peek());
}

void Parser::parseClauses()
{
    failNotSupported(std::format("clauses such as {}", describe(peek())));
}

} // namespace endo::frontend::syntax
