// SPDX-License-Identifier: Apache-2.0
// The frame of the parser: the file, tokens and layout.
#include <algorithm>
#include <array>
#include <utility>

#include <frontend/syntax/Parser.hpp>

namespace endo::frontend::syntax
{

namespace
{
    /// The operators that continue the line above even in the column of the block.
    constexpr auto ContinuingOperators = std::array { Token::ForwardPipe, Token::AmpAmp, Token::PipePipe };
} // namespace

File parse(std::string source, std::string fileName, Diagnostics& diagnostics)
{
    return Parser { std::move(source), std::move(fileName), diagnostics }.parseFile();
}

Parser::Parser(std::string source, std::string fileName, Diagnostics& diagnostics):
    _cursor { std::move(source) },
    _fileName { std::move(fileName) },
    _diagnostics { diagnostics },
    _layout { .column = 1,
              .blockColumn = 1,
              .exprColumn = 1,
              .anchor = 0,
              .semicolon = Semicolon::EndsStatement,
              .operators = { .leastColumn = 1 } }
{
}

File Parser::parseFile()
{
    auto file = File { .name = std::move(_fileName), .statements = {}, .uses = std::nullopt, .nodeCount = 0 };
    readFirst();
    _layout = blockLayout();
    if (peek().word == Word::Uses && peek().range.column == 1 && startsClause(peek()))
    {
        auto const line = peek().serial;
        file.uses = parseEffects();
        endStatement();
        if (_failed)
            recover(line);
    }
    while (!at(Token::EndOfInput))
    {
        auto const statement = peek().serial;
        file.statements.push_back(toStatement(parseItem()));
        endStatement();
        if (_failed)
            recover(statement);
    }
    reportUnclosedComment();
    file.nodeCount = _nodeCount;
    return file;
}

void Parser::take()
{
    if (_failed)
        return;
    auto const wasPeeked = _peekedWord == _cursor.current().serial;
    _cursor.advance();
    // behindWord() may have read the start of the next line for a clause that there is not.
    if (wasPeeked && _ticks == TickMeaning::String)
        _cursor.rereadTick();
    readFirst();
}

/// Looks at a token that has just become the current one.
void Parser::readFirst()
{
    inspectToken();
    findClause();
}

/// Finds out whether the current token begins a line and starts a clause. It does if an operand follows on
/// that line, or on the next one and further right. Otherwise the word is a name.
void Parser::findClause()
{
    auto const& token = peek();
    if (token.isFirstOnLine && isClauseWord(token) && hasOperandBehind())
        _clause = token.serial;
}

/// @return The token behind the current one, a word that could start a clause. A tick in it starts a type
/// name.
SyntaxToken const& Parser::behindWord()
{
    auto const ticks = TickScope { *this, TickMeaning::TypeName };
    _peekedWord = peek().serial;
    return _cursor.next();
}

/// @return Whether an operand follows the current token, a word that could start a clause.
bool Parser::hasOperandBehind()
{
    auto const& next = behindWord();
    auto const& word = peek();
    auto const isBelow = word.isFirstOnLine && next.isFirstOnLine && next.layoutColumn > word.layoutColumn;
    return startsOperand(next) || (isBelow && canStartOperand(next));
}

/// @return Whether a token starts a clause for certain. Only the current token can.
bool Parser::startsClause(SyntaxToken const& token) const noexcept
{
    return _clause != 0 && token.serial == _clause;
}

/// @return Whether the current token starts a definition in the column of the statements of the file or of a
/// module.
///         Such a token is never part of what stands above it, not even in brackets, so a missing bracket
///         does not swallow the rest.
bool Parser::startsDefinition(SyntaxToken const& token) const noexcept
{
    return token.isFirstOnLine && (token.word == Word::Let || token.word == Word::Type)
           && std::ranges::contains(_memberColumns, token.layoutColumn) && _cursor.isAtLineStart();
}

/// @return Whether a token is on a new line that ends the expression before it.
bool Parser::isBoundary(SyntaxToken const& token) const noexcept
{
    auto const isClause = token.isFirstOnLine && token.serial != _layout.anchor && startsClause(token);
    return isClause || isLayoutBoundary(token);
}

/// @return The same, but without regard to clauses that cannot stand there.
bool Parser::isLayoutBoundary(SyntaxToken const& token) const noexcept
{
    if (!token.isFirstOnLine || token.serial == _layout.anchor)
        return false;
    if (startsDefinition(token) || isTerminator(token))
        return true;
    if (token.kind == Token::Pipe || isOperatorOnNewLine(token))
        return token.layoutColumn < _layout.operators.leastColumn
               || token.layoutColumn == _layout.operators.outerColumn;
    return token.layoutColumn <= _layout.column;
}

/// @return Whether a token is a word that ends the current expression. It does so only where another argument
///         could stand, so that it can still be a name.
bool Parser::isTerminator(SyntaxToken const& token) const noexcept
{
    switch (_layout.terminator)
    {
        case Terminator::Clause: return findClauseRule(token, ClauseOwner::Function) != nullptr;
        case Terminator::Because: return token.word == Word::Because;
        case Terminator::None:
        case Terminator::Enclosed:
        case Terminator::LoopHead:
        case Terminator::Condition: return false; // see startsArgument()
    }
    return false;
}

/// @return Whether a token begins a line and is an operator that continues the line above even in the column
///         of the block.
bool Parser::isOperatorOnNewLine(SyntaxToken const& token) noexcept
{
    return token.isFirstOnLine && std::ranges::contains(ContinuingOperators, token.kind);
}

/// @return Whether a token can be a further part of a construct, such as `else` or `| pattern`. On a new
///         line, such a part may stand in the column of the block.
bool Parser::continuesConstruct(SyntaxToken const& token) const noexcept
{
    return !token.isFirstOnLine || token.layoutColumn >= std::min(_layout.column, _layout.blockColumn);
}

/// @return Whether the current token is a word that continues the current construct.
bool Parser::atWord(Word word) const noexcept
{
    return peek().word == word && continuesConstruct(peek());
}

/// @return The range from the start of a range to the end of the token that was taken last.
SourceRange Parser::spanFrom(SourceRange const& start) const noexcept
{
    auto const& last = _cursor.previousRange();
    auto const isEmpty = std::pair { last.endLine, last.endColumn } < std::pair { start.line, start.column };
    return { .line = start.line,
             .column = start.column,
             .endLine = isEmpty ? start.line : last.endLine,
             .endColumn = isEmpty ? start.column : last.endColumn };
}

/// @return The layout inside of a block that starts at the current token.
Parser::Layout Parser::blockLayout() const noexcept
{
    auto layout = _layout;
    auto const& token = peek();
    layout.column = std::max(uint32_t { 1 }, token.layoutColumn);
    layout.blockColumn = layout.column;
    layout.exprColumn = layout.column;
    layout.anchor = token.serial;
    layout.operators = { .leastColumn = layout.column };
    layout.place = Place::Anywhere;
    return layout;
}

/// @return The layout inside of a body that starts at the current token and is no block.
Parser::Layout Parser::bodyLayout(BodyRole role) const noexcept
{
    auto layout = _layout;
    auto const& token = peek();
    layout.place = Place::Anywhere;
    if (layout.operatorRule != OperatorRule::Column)
    {
        layout.operators = operatorsInBrackets(role);
        return layout;
    }
    layout.operators.line = token.lineSerial;
    if (role != BodyRole::Value && role != BodyRole::Scope)
    {
        // A line further right than this one belongs to the first body on this line, as if that stood on
        // a line of its own. To belong to another body, it has to be as far right as that.
        auto const isInner = token.isFirstOnLine || _layout.operators.line == token.lineSerial;
        layout.operators.leastColumn = isInner ? token.layoutColumn : token.lineColumn + 1;
        layout.operators.outerColumn = _layout.exprColumn;
    }
    return layout;
}

/// @return Which lines that begin with an operator belong to a body in brackets. Such a line applies to the
///         whole content of the innermost brackets, or to the whole condition in them, at any indentation.
/// @param role What the body is.
Parser::OperatorLines Parser::operatorsInBrackets(BodyRole role) const noexcept
{
    switch (role)
    {
        case BodyRole::Part:
        case BodyRole::Loop: return { .leastColumn = NoColumn };
        case BodyRole::Function:
            return { .leastColumn = _layout.operatorRule == OperatorRule::Brackets ? 0 : NoColumn };
        case BodyRole::Value:
        case BodyRole::Try: return {};
        case BodyRole::Scope: return _layout.operators;
    }
    return {};
}

/// @return The layout inside of a statement that has no value, such as `assert`. So in brackets, a line that
///         begins with an operator belongs to it.
Parser::Layout Parser::statementLayout() const noexcept
{
    auto layout = _layout;
    if (layout.operatorRule != OperatorRule::Column)
        layout.operators = {};
    return layout;
}

/// @return The layout inside of a condition. It is not complete, so every line that can continue it does. A
///         line that begins with an operator applies to all of it, as if it were the value of a definition.
Parser::Layout Parser::headLayout(Place place) const noexcept
{
    auto layout = _layout;
    layout.place = place;
    if (layout.operatorRule == OperatorRule::Column)
    {
        layout.operators = { .leastColumn = std::min(_layout.column, _layout.operators.leastColumn),
                             .line = peek().lineSerial };
        return layout;
    }
    layout.operators = {};
    layout.operatorRule = OperatorRule::Condition;
    return layout;
}

/// @return The layout inside of brackets: line breaks do not matter.
Parser::Layout Parser::bracketLayout(Semicolon semicolon) const noexcept
{
    return { .column = 0,
             .blockColumn = _layout.blockColumn,
             .exprColumn = 0,
             .anchor = peek().serial,
             .semicolon = semicolon,
             .firstArms = static_cast<uint32_t>(_armColumns.size()),
             .terminator = canClauseFollow() ? Terminator::Enclosed : Terminator::None,
             .operatorRule = OperatorRule::Brackets };
}

/// @return The layout inside of braces: lines in the column of the current token or further left start
///         a new field or statement.
Parser::Layout Parser::fieldLayout(Semicolon semicolon) const noexcept
{
    auto const& token = peek();
    return { .column = token.layoutColumn,
             .blockColumn = token.isFirstOnLine ? token.layoutColumn : _layout.blockColumn,
             .exprColumn = token.layoutColumn,
             .anchor = token.serial,
             .semicolon = semicolon,
             .firstArms = static_cast<uint32_t>(_armColumns.size()),
             .terminator = canClauseFollow() ? Terminator::Enclosed : Terminator::None,
             .operatorRule = OperatorRule::Brackets };
}

Parser::TickScope::~TickScope()
{
    _parser._ticks = _saved;
    _parser._cursor.lexer().setTickMeaning(_saved);
    // The token behind a type or clause has been read already. It can be a string that starts a line.
    if (_saved == TickMeaning::String && !_parser._failed)
        _parser._cursor.rereadTick();
}

Parser::Nesting::Nesting(Parser& parser): _parser { parser }
{
    if (++_parser._nesting > MaxDepth)
        _parser.failTooDeep(_parser.peek().range);
}

ExprPtr Parser::errorExpr()
{
    return make<Expr>(spanFrom(_cursor.current().range), ErrorExpr {});
}

PatternPtr Parser::errorPattern()
{
    return make<Pattern>(spanFrom(_cursor.current().range), ErrorPattern {});
}

/// Makes a statement of an expression.
StmtPtr Parser::toStatement(Item item)
{
    if (item.stmt)
        return std::move(item.stmt);
    return make<Stmt>(item.range, ExprStmt { .expr = std::move(item.expr) });
}

/// Makes an expression of a statement, by putting a block around it.
ExprPtr Parser::toExpression(Item item, BlockStyle style)
{
    if (item.expr && style == BlockStyle::Layout)
        return std::move(item.expr);
    auto const range = item.range;
    auto statements = std::vector<StmtPtr> {};
    statements.push_back(toStatement(std::move(item)));
    return make<Expr>(range, Block { .style = style, .statements = std::move(statements) });
}

} // namespace endo::frontend::syntax
