// SPDX-License-Identifier: Apache-2.0
// Statements and blocks.
#include <algorithm>
#include <array>
#include <format>
#include <optional>
#include <utility>

#include <frontend/syntax/Parser.hpp>
#include <frontend/syntax/PromptText.hpp>
#include <frontend/syntax/ShellText.hpp>
#include <frontend/syntax/Table.hpp>

namespace endo::frontend::syntax
{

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
    if (at(Token::EndOfInput) || isBehindModule() || (isSeparated && !token.isFirstOnLine)
        || (token.isFirstOnLine && token.layoutColumn == _layout.column && !isMisplacedOperator))
        return;
    if (failMisplacedClause())
        return;
    if (isMisplacedOperator)
        fail(token.range,
             std::format("a line that starts with {} in this column continues nothing", describe(token)),
             "indent it to continue the line above");
    else if (at(Token::Pipe) && !token.isFirstOnLine)
        fail(token.range,
             _dialect == Dialect::Prompt
                 ? forDialect("a '|' between commands is only available at the prompt")
                 : "a '|' without a command in front of it is only available at the prompt",
             _dialect == Dialect::Prompt ? "to pass a value to a function, write '|>'"
                                         : "to pass a value to a function, write '|>'; to run programs, "
                                           "write & in front of the first");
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
    auto item = readItem();
    checkPathInComment();
    return item;
}

Parser::Item Parser::readItem()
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
    auto const* const rule = findRow(Rules, peek().word, &StatementRule::word);
    if (rule != nullptr)
        return (this->*rule->parse)();
    if (auto const* const declaration = findDeclaration())
        return parseDeclaration(*declaration);
    inspectStatementStart();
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
    if (startsDefinition(token))
        return false;
    if (style == BlockStyle::Braces)
        return isSeparated || isBoundary(token);
    if (token.layoutColumn > _layout.column && !failMisplacedClause())
        fail(token.range,
             "this line is indented further than the statement above it, which cannot go on here",
             "start it in the same column");
    return token.layoutColumn == _layout.column;
}

/// Reads the rest of a block whose first statement has been read. The layout is that of the block.
/// @return The block, or just the expression if a block without braces has nothing else.
ExprPtr Parser::parseBlock(BlockStyle style, Item first)
{
    // parseItem() has set the anchor to the first token of the statement.
    auto const placeholders = _placeholders;
    auto lostNames = std::optional<std::vector<std::string>> {};
    auto lostRange = SourceRange {};
    auto const goesOn = [&] {
        if (hasNextStatement(style))
            return true;
        if (style != BlockStyle::Layout)
            return false;
        // Nothing around the block goes on with one of these, so fail while the block still can. Behind a
        // clause that ends with a block, the '=' of the function follows.
        constexpr auto Closing = std::array { Token::RndClose, Token::BracketClose, Token::BraceClose };
        auto const isMisplaced =
            std::ranges::contains(Closing, peek().kind) || (at(Token::Equal) && !canClauseFollow());
        // At the prompt, a line that begins with one is a part of its own: only that is wrong, not the block.
        auto const isNextPart = _dialect == Dialect::Prompt && peek().isFirstOnLine;
        if (_layout.surrounding == Surrounding::Statement && isMisplaced && !isNextPart)
            failExpected("the end of the statement");
        auto const range = _cursor.current().range;
        lostNames = recoverInBlock(_layout.anchor);
        lostRange = range;
        _placeholders = placeholders;
        return lostNames.has_value();
    };
    if (!goesOn())
        return toExpression(std::move(first), style);

    auto const start = first.range;
    auto statements = std::vector<StmtPtr> {};
    auto const add = [&](Item item) {
        statements.push_back(toStatement(std::move(item)));
        // It also tells the later steps that the lines behind it may be read in a wrong way.
        if (auto names = std::exchange(lostNames, std::nullopt))
            statements.push_back(make<Stmt>(lostRange, ErrorStmt { .names = *std::move(names) }));
    };
    add(std::move(first));
    auto isLast = false;
    while (!isLast)
    {
        auto item = parseItem();
        isLast = !goesOn();
        add(std::move(item));
    }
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
        // In brackets, a line further left still belongs to a definition or `fun` that nothing else in them
        // follows.
        auto const isInBrackets = layout.surrounding != Surrounding::Statement;
        if (role == BodyRole::Scope || (role == BodyRole::Value && isInBrackets))
        {
            layout.operatorColumn = std::min(layout.operatorColumn, _layout.operatorColumn);
            layout.pipeColumn = std::min(layout.pipeColumn, _layout.pipeColumn);
        }
        else if (role == BodyRole::Function && layout.surrounding == Surrounding::Brackets)
        {
            layout.operatorColumn = 0;
            layout.pipeColumn = 0;
        }
        else if (role == BodyRole::Arm)
        {
            layout.pipeColumn = armPipeColumn(layout.pipeColumn);
        }
        auto const scope = LayoutScope { *this, layout };
        return parseBlock(BlockStyle::Layout, parseItem());
    }

    auto layout = bodyLayout(role);
    // `= let x = 1` can go on below the `let`. Everything else on the same line is one statement, and
    // the lines below continue it if they are indented.
    if (token.word == Word::Let)
    {
        layout.column = token.layoutColumn;
        auto const scope = LayoutScope { *this, layout };
        return parseBlock(BlockStyle::Layout, parseItem());
    }
    auto const scope = LayoutScope { *this, layout };
    return toExpression(parseItem(), BlockStyle::Layout);
}

Parser::Item Parser::parseWhile()
{
    static constexpr auto Head =
        HeadRule { .closer = Word::Do, .text = "'do'", .relation = "after the condition of", .hint = {} };
    auto const nesting = Nesting { *this };
    auto const opening = Opening { .text = "while", .range = peek().range };
    take();
    auto condition = parseHead(Head, opening);
    auto clauses = Clauses {};
    auto body = parseLoopBody(opening, clauses);
    failOperatorBehindLoop(opening);
    return itemOf(make<Stmt>(
        spanFrom(opening.range),
        While { .condition = std::move(condition), .clauses = std::move(clauses), .body = std::move(body) }));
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
    // `for x in *.txt do`: nothing else in the language starts with a `*`.
    if (auto const files = wordOf(_cursor.restOfLine(peek().range)); files.starts_with('*'))
        fail(peek().range,
             "a pattern is no list of files",
             std::format("write (& ls -d {} | (lines))?", shownCode(files)));
    auto source = parseHead(Head, opening);
    auto clauses = Clauses {};
    auto body = parseLoopBody(opening, clauses);
    failOperatorBehindLoop(opening);
    return itemOf(make<Stmt>(spanFrom(opening.range),
                             For { .pattern = std::move(pattern),
                                   .source = std::move(source),
                                   .clauses = std::move(clauses),
                                   .body = std::move(body) }));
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
    auto const scope = LayoutScope { *this, _layout };
    auto value = parseExpr();
    return itemOf(make<Stmt>(
        spanFrom(start),
        Yield { .kind = isSequence ? YieldKind::Sequence : YieldKind::Element, .value = std::move(value) }));
}

/// Reads the body of a loop, which can start with clauses.
/// @param opening The loop.
/// @param clauses Receives them.
ExprPtr Parser::parseLoopBody(Opening const& opening, Clauses& clauses)
{
    auto const isClauseOnLine =
        !peek().isFirstOnLine && findClauseRule(peek(), ClauseOwner::Loop) != nullptr && hasOperandBehind();
    if (isClauseOnLine)
        failClause(ClausePlace::OnSameLine);
    if (!startsLoopClause())
    {
        auto body = parseBody("do", opening);
        auto const isBehind = startsClause(peek()) && peek().layoutColumn > _layout.column
                              && findClauseRule(peek(), ClauseOwner::Loop) != nullptr;
        if (isBehind)
            failClause(ClausePlace::AtLoop);
        return body;
    }

    auto const scope = LayoutScope { *this, blockLayout() };
    clauses = parseClauses(ClauseOwner::Loop);
    if (at(Token::EndOfInput) || peek().layoutColumn < _layout.column || !peek().startsStatement())
        failExpected("a statement behind the clauses at the start", "of", opening);
    return _failed ? errorExpr() : parseBlock(BlockStyle::Layout, parseItem());
}

} // namespace endo::frontend::syntax
