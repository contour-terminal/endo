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
    constexpr auto ContinuingOperators =
        std::array { Token::ForwardPipe, Token::Pipe, Token::AmpAmp, Token::PipePipe };
} // namespace

File parse(std::string source, std::string fileName, Diagnostics& diagnostics)
{
    return Parser { std::move(source), std::move(fileName), diagnostics }.parseFile();
}

Parser::Parser(std::string source, std::string fileName, Diagnostics& diagnostics):
    _cursor { std::move(source) },
    _fileName { std::move(fileName) },
    _diagnostics { diagnostics },
    _layout { .column = 1, .blockColumn = 1, .anchor = 0, .semicolon = Semicolon::EndsStatement }
{
}

File Parser::parseFile()
{
    auto file = File { .name = std::move(_fileName), .statements = {}, .uses = std::nullopt, .nodeCount = 0 };
    reportTab();
    _layout.column = std::max(uint32_t { 1 }, peek().layoutColumn);
    _layout.blockColumn = _layout.column;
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
    _cursor.advance();
    reportTab();
}

/// @return Whether a token is on a new line that ends the expression before it.
bool Parser::isBoundary(SyntaxToken const& token) const noexcept
{
    if (!token.isFirstOnLine || token.serial == _layout.anchor)
        return false;
    if (token.startsDefinition())
        return true;
    if (token.layoutColumn == _layout.column)
        return !std::ranges::contains(ContinuingOperators, token.kind);
    return token.layoutColumn < _layout.column;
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

/// @return The layout inside of brackets: line breaks do not matter.
Parser::Layout Parser::bracketLayout(Semicolon semicolon) const noexcept
{
    return {
        .column = 0, .blockColumn = _layout.blockColumn, .anchor = peek().serial, .semicolon = semicolon
    };
}

/// @return The layout inside of braces: lines in the column of the current token or further left start
///         a new field or statement.
Parser::Layout Parser::fieldLayout(Semicolon semicolon) const noexcept
{
    auto const& token = peek();
    return { .column = token.layoutColumn,
             .blockColumn = token.isFirstOnLine ? token.layoutColumn : _layout.blockColumn,
             .anchor = token.serial,
             .semicolon = semicolon };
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
