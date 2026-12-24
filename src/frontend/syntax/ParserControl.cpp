// SPDX-License-Identifier: Apache-2.0
// The expressions that hold blocks: braces, `if`, `match`, `try`, `fun`, `lazy`, `seq` and `let … in`.
#include <algorithm>
#include <span>
#include <utility>

#include <frontend/syntax/Parser.hpp>

namespace endo::frontend::syntax
{

/// `{ name = value; … }`, `{ record with name = value; … }` or a block.
ExprPtr Parser::parseBraces()
{
    auto const start = peek().range;
    take();
    return startsField() ? parseRecord(start) : parseBracedBlock(start);
}

/// @return Whether a field of a record starts at the current token. It can have the name of a keyword.
bool Parser::startsField()
{
    if (!at(Token::Identifier))
        return false;
    auto const next = _cursor.next().kind;
    return next == Token::Equal || next == Token::Colon || (next == Token::Semicolon && peek().isName());
}

/// Reads the fields of a record.
/// @param start The brace, which has been taken.
ExprPtr Parser::parseRecord(SourceRange const& start)
{
    auto fields = parseFields({ .text = "{", .range = start });
    return make<Expr>(spanFrom(start), Record { .fields = std::move(fields) });
}

/// Reads statements, or `record with` and fields.
/// @param start The brace, which has been taken.
ExprPtr Parser::parseBracedBlock(SourceRange const& start)
{
    auto const opening = Opening { .text = "{", .range = start };
    if (at(Token::BraceClose))
        fail(spanFrom(start), "there is nothing between the braces", "write () for no value");

    auto first = Item {};
    {
        auto const scope = LayoutScope { *this, fieldLayout(Semicolon::EndsStatement) };
        first = parseItem();
        if (!first.expr || peek().word != Word::With)
        {
            auto block = parseBlock(BlockStyle::Braces, std::move(first));
            _layout.column = 0; // the brace may stand anywhere
            expect(Token::BraceClose, "to close", opening, "the statements of a block are separated by ';'");
            block->range = spanFrom(opening.range);
            return block;
        }
        take();
    }
    auto fields = parseFields(opening);
    return make<Expr>(spanFrom(opening.range),
                      Update { .base = std::move(first.expr), .fields = std::move(fields) });
}

/// Takes the `;` behind a field of a record, which a line break can replace.
/// @return Whether another field can follow.
bool Parser::endField()
{
    if (!at(Token::Semicolon))
        return isBoundary(peek()) && !startsDefinition(peek()) && !startsClause(peek());
    take();
    return true;
}

/// Reads fields up to the `}`, and takes it. They are separated by `;` or line breaks.
std::vector<FieldInit> Parser::parseFields(Opening const& opening)
{
    auto const scope = LayoutScope { *this, fieldLayout(Semicolon::EndsElement) };
    auto fields = std::vector<FieldInit> {};
    while (!at(Token::BraceClose) && !_failed)
    {
        _layout.anchor = peek().serial;
        auto const start = peek().range;
        auto name = peek().text;
        if (!at(Token::Identifier))
            failExpected("the name of a field");
        take();
        auto form = FieldForm::Bare;
        auto value = ExprPtr {};
        if (at(Token::Equal))
        {
            take();
            form = FieldForm::WithValue;
            value = parseBody("=", opening, BodyRole::Value);
        }
        else if (at(Token::Colon))
        {
            failExpected("'=' after the name of a field", "a field is written as in { name = \"a\" }");
        }
        if (form == FieldForm::Bare)
            value = make<Expr>(spanFrom(start), Name { name });
        fields.push_back(FieldInit {
            .range = spanFrom(start), .name = std::move(name), .form = form, .value = std::move(value) });
        if (!endField())
            break;
    }
    if (fields.empty())
        failExpected("a field", "in", opening, "write { record with name = value }");
    _layout.column = 0; // the brace may stand anywhere
    expect(Token::BraceClose,
           "to close",
           opening,
           at(Token::Comma) ? "the fields of a record are separated by ';'"
                            : "write a field as name = value");
    return fields;
}

/// @param word `else` or `elif`.
/// @param ifColumn The column of the `if` whose last body has been read.
/// @return Whether the current token is this word and belongs to this `if`.
bool Parser::startsBranch(Word word, uint32_t ifColumn) const noexcept
{
    if (!atWord(word))
        return false;
    // If the line is further left than every `if` that is open, the innermost one takes it.
    auto const& token = peek();
    return !token.isFirstOnLine || ifColumn <= token.layoutColumn || _layout.ifColumn > token.layoutColumn;
}

/// `if a then b elif c then d else e`
ExprPtr Parser::parseIf()
{
    static constexpr auto Head = HeadRule { .closer = Word::Then,
                                            .text = "'then'",
                                            .relation = "after the condition of",
                                            .hint = "write: if condition then value else value" };
    auto const start = peek().range;
    auto const column = peek().layoutColumn;
    auto opening = Opening { .text = "if", .range = start };
    auto conditional = If { .branches = {}, .otherwise = nullptr };
    do
    {
        opening = { .text = conditional.branches.empty() ? "if" : "elif", .range = peek().range };
        take();
        auto condition = parseHead(Head, opening);
        auto inside = _layout;
        inside.ifColumn = std::min(inside.ifColumn, column);
        auto const scope = LayoutScope { *this, inside };
        auto body = parseBody("then", opening);
        conditional.branches.push_back(
            { .range = spanFrom(opening.range), .condition = std::move(condition), .body = std::move(body) });
    } while (startsBranch(Word::Elif, column));
    if (startsBranch(Word::Else, column))
    {
        take();
        conditional.otherwise = parseBody("else", opening);
    }
    // Later each `elif` becomes an `if` in the `else` before it.
    auto const extraLevels = conditional.branches.size() - 1;
    return make<Expr>(spanFrom(start), std::move(conditional), extraLevels);
}

/// `match a, b with | …`
ExprPtr Parser::parseMatch()
{
    static constexpr auto Head =
        HeadRule { .closer = Word::With, .text = "'with'", .relation = "after the value of", .hint = {} };
    auto const opening = Opening { .text = "match", .range = peek().range };
    take();
    auto subject = parseHead(Head, opening);
    auto arms = parseArms(opening);
    return make<Expr>(spanFrom(opening.range),
                      Match { .subject = std::move(subject), .arms = std::move(arms) });
}

/// @return Whether an arm of the innermost `match` or `try` starts at the current token. If it begins a
///         line, the column tells to which of those that are open it belongs.
bool Parser::startsArm()
{
    auto const& token = peek();
    if (!at(Token::Pipe) || !continuesConstruct(token))
        return false;
    if (!token.isFirstOnLine)
        return true;

    auto& column = _armColumns.back();
    auto const outer = std::span { _armColumns }
                           .subspan(_layout.firstArms)
                           .first(_armColumns.size() - _layout.firstArms - 1);
    if (token.layoutColumn == column)
        return true;
    if (std::ranges::contains(outer, token.layoutColumn))
        return false;
    if (column == 0)
    {
        // The first arm that begins a line sets the column.
        column = token.layoutColumn;
        return true;
    }
    if (token.layoutColumn > column)
        failBesideArms();
    else if (!std::ranges::contains(outer, uint32_t { 0 }))
        fail(token.range,
             "this arm is in the column of no arm above it",
             "start it in the same column as the other arms of its 'match' or 'try'");
    return false;
}

/// Fails because the current token, a `|` that begins a line, stands beside the arms. A command could go on
/// with it, but none stands in front of it.
void Parser::failBesideArms()
{
    fail(peek().range,
         "an arm stands in the column of the other arms",
         "a line that begins with '|' further right only continues a command at the end of the line above");
}

/// Reads the arms of a `match` or `try`.
std::vector<Arm> Parser::parseArms(Opening const& opening)
{
    auto arms = std::vector<Arm> {};
    _armColumns.push_back(0);
    while (startsArm())
    {
        auto const isBehindArm = !arms.empty() && !peek().isFirstOnLine;
        auto const arm = Opening { .text = "|", .range = peek().range };
        take();
        auto pattern = parsePattern();
        // `| A -> cat f | sort` and an arm below would be an arm `sort | …`, which matches anything.
        if (isBehindArm && std::holds_alternative<OrPattern>(pattern->node)
            && pattern->range.endLine != arm.range.line)
            fail(arm.range,
                 forDialect("a '|' between commands is only available at the prompt"),
                 "if an arm starts here, write it on a line of its own");
        auto guard = ExprPtr {};
        if (atWord(Word::When))
        {
            take();
            guard = parseGuard();
        }
        auto hint = std::string_view { "write: | pattern -> value" };
        if (at(Token::Equal))
            hint = "write '->', not '=' or '=>'";
        else if (isBehindArm)
            hint = _dialect == Dialect::Prompt ? "to join commands with '|', write '&' in front of the first"
                                               : "a '|' between commands is only available at the prompt";
        expect(Token::Arrow, guard ? "after the condition of" : "after the pattern of", arm, hint);
        auto body = parseBody("->", arm, BodyRole::Arm);
        arms.push_back({ .range = spanFrom(arm.range),
                         .pattern = std::move(pattern),
                         .guard = std::move(guard),
                         .body = std::move(body) });
    }
    _armColumns.pop_back();
    if (arms.empty())
        failExpected("'| pattern -> value'", "for", opening);
    return arms;
}

/// `try a with | …` or `try a finally b`
ExprPtr Parser::parseTry()
{
    auto const opening = Opening { .text = "try", .range = peek().range };
    take();
    auto body = parseBody("try", opening);
    if (atWord(Word::Finally))
    {
        take();
        auto cleanup = parseBody("finally", opening);
        return make<Expr>(spanFrom(opening.range),
                          TryFinally { .body = std::move(body), .cleanup = std::move(cleanup) });
    }
    if (atWord(Word::With))
        take();
    else
        failExpected("'with' or 'finally'", "after the body of", opening);
    auto arms = parseArms(opening);
    return make<Expr>(spanFrom(opening.range), TryWith { .body = std::move(body), .arms = std::move(arms) });
}

/// `fun x y -> body`
ExprPtr Parser::parseLambda()
{
    auto const opening = Opening { .text = "fun", .range = peek().range };
    take();
    auto parameters = parseParameters();
    failReservedAs();
    if (parameters.empty())
    {
        failExpected("a parameter", "behind", opening, "write: fun x -> value, or fun () -> value");
    }
    auto type = at(Token::Colon) ? parseTypeAnnotation(ArrowMeaning::EndsType) : TypePtr {};
    expect(Token::Arrow,
           "after the parameters of",
           opening,
           at(Token::Equal) ? "write '->', not '=' or '=>'" : "write: fun x -> value");
    auto body = parseBody("->", opening, BodyRole::Function);
    return make<Expr>(spanFrom(opening.range),
                      Lambda { .parameters = std::move(parameters),
                               .type = std::move(type),
                               .clauses = {},
                               .body = std::move(body) });
}

/// `lazy f x`, or a block below it.
ExprPtr Parser::parseLazy()
{
    auto const nesting = Nesting { *this };
    auto const opening = Opening { .text = "lazy", .range = peek().range };
    take();
    auto body = peek().isFirstOnLine ? parseBody("lazy", opening) : parseApplication();
    return make<Expr>(spanFrom(opening.range), Lazy { .body = std::move(body) });
}

/// `seq { … }`
ExprPtr Parser::parseSeq()
{
    auto const opening = Opening { .text = "seq", .range = peek().range };
    take();
    if (!at(Token::BraceOpen))
        failExpected("'{'", "after", opening, "write: seq { yield 1; yield 2 }");
    // Unlike other braces, these can be empty.
    auto const start = peek().range;
    auto const isEmpty = at(Token::BraceOpen) && _cursor.next().kind == Token::BraceClose;
    if (isEmpty)
    {
        take();
        take();
    }
    auto body = isEmpty || _failed
                    ? make<Expr>(spanFrom(start), Block { .style = BlockStyle::Braces, .statements = {} })
                    : parseBraces();
    return make<Expr>(spanFrom(opening.range), Seq { .body = std::move(body) });
}

/// `let … in body` where only an expression can stand.
ExprPtr Parser::parseLetIn()
{
    auto const opening = Opening { .text = "let", .range = peek().range };
    auto item = parseLetItem();
    if (item.expr)
        return std::move(item.expr);
    if (!_failed)
    {
        failExpected(
            "'in'", "after", opening, "without 'in', a definition is a statement on a line of its own");
        // At the prompt, `x > 3 && let a = 1` is rather a mistake than the start of something longer.
        _isIncomplete = _isIncomplete && _layout.surrounding != Surrounding::Statement;
    }
    return toExpression(std::move(item), BlockStyle::Layout);
}

} // namespace endo::frontend::syntax
