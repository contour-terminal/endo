// SPDX-License-Identifier: Apache-2.0
// The frame of the parser: the file, tokens and layout.
#include <algorithm>
#include <array>
#include <ranges>
#include <string_view>
#include <utility>

#include <frontend/syntax/Parser.hpp>
#include <frontend/syntax/PromptText.hpp>

namespace endo::frontend::syntax
{

namespace
{
    /// The operators that continue the line above even in the column of the block.
    constexpr auto ContinuingOperators = std::array { Token::ForwardPipe, Token::AmpAmp, Token::PipePipe };

    /// What stands behind `requires` in the line that asks for a proof of the whole file.
    constexpr auto ProofWord = std::string_view { "proof" };

    /// Only in front of `proof` in the first column.
    constexpr auto WithoutWord = std::string_view { "without" };
} // namespace

File parse(std::string source, std::string fileName, Diagnostics& diagnostics)
{
    return Parser { std::move(source), std::move(fileName), diagnostics }.parseFile();
}

Parser::Parser(std::string source, std::string fileName, Diagnostics& diagnostics):
    Parser { std::move(source), std::move(fileName), nullptr, diagnostics }
{
}

Parser::Parser(std::string source, WordScope const& scope, Diagnostics& diagnostics):
    Parser { std::move(source), std::string {}, &scope, diagnostics }
{
}

Parser::Parser(std::string source, std::string fileName, WordScope const* scope, Diagnostics& diagnostics):
    _cursor { std::move(source), scope == nullptr ? Dialect::File : Dialect::Prompt },
    _fileName { std::move(fileName) },
    _diagnostics { diagnostics },
    _dialect { scope == nullptr ? Dialect::File : Dialect::Prompt },
    _scope { scope },
    _layout { .column = 1,
              .blockColumn = 1,
              .anchor = 0,
              .semicolon = Semicolon::EndsStatement,
              .operatorColumn = 1,
              .pipeColumn = 1 }
{
}

/// `requires proof` or `without proof`
ProofLine Parser::parseProofLine(ProofWish wish)
{
    auto const start = peek().range;
    take(); // the first word
    take(); // the `proof`
    return { .range = spanFrom(start), .wish = wish };
}

File Parser::parseFile()
{
    auto file = File { .name = std::move(_fileName),
                       .statements = {},
                       .uses = std::nullopt,
                       .proof = std::nullopt,
                       .nodeCount = 0,
                       .comments = {} };
    readFirst();
    _layout = blockLayout();
    if (peek().word == Word::Uses && peek().range.column == 1 && startsClause(peek()))
    {
        auto const line = peek().serial;
        file.uses = parseEffects();
        endStatement();
        if (_failed)
            recoverIn(file.statements, line);
    }
    auto const isRequired = peek().word == Word::Requires && startsClause(peek());
    // Nothing is defined yet that the word could be a name of.
    auto const isWaived = _dialect == Dialect::File && peek().text == WithoutWord;
    if ((isRequired || isWaived) && peek().range.column == 1 && behindWord().text == ProofWord)
    {
        auto const line = peek().serial;
        file.proof = parseProofLine(isRequired ? ProofWish::Required : ProofWish::Waived);
        endStatement();
        if (_failed)
            recoverIn(file.statements, line);
    }
    while (!at(Token::EndOfInput))
    {
        auto const statement = peek().serial;
        file.statements.push_back(toStatement(parseItem()));
        endStatement();
        if (_failed)
            recoverIn(file.statements, statement);
        _isQuiet = false;
    }
    reportUnclosedComment();
    file.nodeCount = _nodeCount;
    file.comments = _cursor.comments();
    return file;
}

void Parser::take()
{
    if (_failed)
        return;
    noteToken();
    auto const wasPeeked = _peekedWord == _cursor.current().serial;
    _cursor.advance();
    // behindWord() may have read the start of the next line for a clause that there is not.
    if (wasPeeked && _ticks == TickMeaning::String)
        _cursor.rereadTick();
    readFirst();
}

/// Keeps the current token for ParsedLine::tokens. Files need none.
void Parser::noteToken()
{
    if (_dialect == Dialect::File)
        return;
    auto const& token = _cursor.current();
    _taken.push_back(
        { .kind = token.kind,
          .word = token.word,
          .range = token.range,
          .isBareWord = token.isBareWord,
          .startsPart = token.range.line == _partStart.line && token.range.column == _partStart.column,
          .hasSpaceBefore = token.hasSpaceBefore });
}

/// Looks at a token that has just become the current one.
void Parser::readFirst()
{
    if (_environmentColumn || _cursor.mode() == ReadMode::Command)
        checkComment(peek());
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
    auto const isType = token.word == Word::Type
                        || ((token.word == Word::Gc || token.word == Word::Own)
                            && !markOfType(_cursor.restOfLine(token.range)).empty());
    return token.isFirstOnLine && (token.word == Word::Let || isType)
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
    if (token.kind == Token::Pipe)
        return token.layoutColumn < _layout.pipeColumn || isArmColumn(token.layoutColumn);
    if (isOperatorOnNewLine(token))
        return token.layoutColumn < _layout.operatorColumn;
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
    layout.anchor = token.serial;
    layout.operatorColumn = layout.column;
    layout.pipeColumn = layout.column;
    layout.place = Place::Anywhere;
    layout.division = Division::Never;
    return layout;
}

/// @param role What a body is that starts at the current token and is no block.
/// @return The layout inside of it.
Parser::Layout Parser::bodyLayout(BodyRole role) const noexcept
{
    auto layout = _layout;
    layout.place = Place::Anywhere;
    // What a definition defines is a whole expression.
    if (role == BodyRole::Value)
        return layout;
    layout.division = Division::Never;
    if (role == BodyRole::Scope)
        return layout;
    auto const isWhole = role == BodyRole::Function && _layout.surrounding == Surrounding::Brackets;
    auto const& token = peek();
    if (isWhole)
        layout.operatorColumn = 0;
    else
        layout.operatorColumn = token.isFirstOnLine ? token.layoutColumn : NoColumn;
    layout.pipeColumn = role == BodyRole::Arm ? armPipeColumn(layout.operatorColumn) : layout.operatorColumn;
    return layout;
}

/// @param otherwise The result as long as no arm of the innermost `match` or `try` begins a line.
/// @return Where a line that begins with `|` has to start at least to continue a command in an arm.
uint32_t Parser::armPipeColumn(uint32_t otherwise) const noexcept
{
    auto const column = _armColumns.back();
    return column != 0 ? column + 1 : otherwise;
}

/// @return Whether the arms of a `match` or `try` that is open begin in a column.
bool Parser::isArmColumn(uint32_t column) const noexcept
{
    return std::ranges::contains(_armColumns | std::views::drop(_layout.firstArms), column);
}

/// @return The layout inside of a condition. It is not complete, so every line that can continue it does. A
///         line that begins with an operator applies to all of it, as if it were the value of a definition.
Parser::Layout Parser::headLayout(Place place) const noexcept
{
    auto layout = _layout;
    layout.place = place;
    layout.division = Division::Never;
    if (layout.surrounding == Surrounding::Statement)
    {
        layout.operatorColumn = std::min(_layout.column, _layout.operatorColumn);
        return layout;
    }
    layout.operatorColumn = 0;
    layout.surrounding = Surrounding::Condition;
    return layout;
}

/// @return The layout inside of brackets: line breaks do not matter.
Parser::Layout Parser::bracketLayout(Semicolon semicolon) const noexcept
{
    auto const closer = at(Token::BracketOpen) ? ']' : '}';
    return { .column = 0,
             .blockColumn = _layout.blockColumn,
             .anchor = peek().serial,
             .semicolon = semicolon,
             .firstArms = static_cast<uint32_t>(_armColumns.size()),
             .terminator = canClauseFollow() ? Terminator::Enclosed : Terminator::None,
             .surrounding = Surrounding::Brackets,
             .closer = at(Token::RndOpen) ? '\0' : closer };
}

/// @return The layout inside of braces: lines in the column of the current token or further left start
///         a new field or statement.
Parser::Layout Parser::fieldLayout(Semicolon semicolon) const noexcept
{
    auto const& token = peek();
    return { .column = token.layoutColumn,
             .blockColumn = token.isFirstOnLine ? token.layoutColumn : _layout.blockColumn,
             .anchor = token.serial,
             .semicolon = semicolon,
             .firstArms = static_cast<uint32_t>(_armColumns.size()),
             .terminator = canClauseFollow() ? Terminator::Enclosed : Terminator::None,
             .surrounding = Surrounding::Brackets,
             .closer = '}' };
}

Parser::TickScope::~TickScope()
{
    _parser._ticks = _saved;
    _parser._cursor.setTickMeaning(_saved);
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
