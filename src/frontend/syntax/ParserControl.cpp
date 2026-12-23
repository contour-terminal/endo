// SPDX-License-Identifier: Apache-2.0
// The expressions that hold blocks: braces, `if`, `match`, `try`, `fun`, `lazy`, `seq` and `let … in`.
#include <utility>

#include <frontend/syntax/Parser.hpp>

namespace endo::frontend::syntax
{

/// `{ name = value; … }`, `{ record with name = value; … }` or a block.
ExprPtr Parser::parseBraces()
{
    auto const opening = Opening { .text = "{", .range = peek().range };
    take();
    if (at(Token::BraceClose))
        fail(spanFrom(opening.range), "there is nothing between the braces", "write () for no value");

    // It is a record if a field comes first. A field can have the name of a keyword.
    if (at(Token::Identifier))
    {
        auto const next = _cursor.next().kind;
        if (next == Token::Equal || (next == Token::Semicolon && peek().isName()))
        {
            auto fields = parseFields(opening);
            return make<Expr>(spanFrom(opening.range), Record { .fields = std::move(fields) });
        }
    }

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
        auto value = ExprPtr {};
        if (at(Token::Equal))
        {
            take();
            value = parseBody("=", opening);
        }
        fields.push_back(
            FieldInit { .range = spanFrom(start), .name = std::move(name), .value = std::move(value) });
        if (at(Token::Semicolon))
            take();
        else if (!isBoundary(peek()) || peek().startsDefinition())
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

/// `if a then b elif c then d else e`
ExprPtr Parser::parseIf()
{
    auto const start = peek().range;
    auto opening = Opening { .text = "if", .range = start };
    auto conditional = If { .branches = {}, .otherwise = nullptr };
    do
    {
        opening = { .text = conditional.branches.empty() ? "if" : "elif", .range = peek().range };
        take();
        auto condition = parseExpr();
        expectWord(Word::Then,
                   "then",
                   "after the condition of",
                   opening,
                   at(Token::Equal) ? "'==' compares two values"
                                    : "write: if condition then value else value");
        auto body = parseBody("then", opening);
        conditional.branches.push_back(
            { .range = spanFrom(opening.range), .condition = std::move(condition), .body = std::move(body) });
    } while (atWord(Word::Elif));
    if (atWord(Word::Else))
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
    auto const opening = Opening { .text = "match", .range = peek().range };
    take();
    auto const start = peek().range;
    auto subject = parseExpr();
    if (at(Token::Comma))
        subject = parseTupleRest(start, std::move(subject));
    expectWord(Word::With, "with", "after the value of", opening);
    auto arms = parseArms(opening);
    return make<Expr>(spanFrom(opening.range),
                      Match { .subject = std::move(subject), .arms = std::move(arms) });
}

/// Reads the arms of a `match` or `try`.
std::vector<Arm> Parser::parseArms(Opening const& opening)
{
    auto arms = std::vector<Arm> {};
    while (at(Token::Pipe) && continuesConstruct(peek()))
    {
        auto const arm = Opening { .text = "|", .range = peek().range };
        take();
        auto pattern = parsePattern();
        auto guard = ExprPtr {};
        if (atWord(Word::When))
        {
            take();
            guard = parseExpr();
        }
        expect(Token::Arrow,
               guard ? "after the condition of" : "after the pattern of",
               arm,
               at(Token::Equal) ? "write '->', not '=' or '=>'" : "write: | pattern -> value");
        auto body = parseBody("->", arm);
        arms.push_back({ .range = spanFrom(arm.range),
                         .pattern = std::move(pattern),
                         .guard = std::move(guard),
                         .body = std::move(body) });
    }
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
    if (parameters.empty())
        failExpected("a parameter", "behind", opening, "write: fun x -> value, or fun () -> value");
    auto type = at(Token::Colon) ? parseTypeAnnotation(ArrowMeaning::EndsType) : TypePtr {};
    expect(Token::Arrow,
           "after the parameters of",
           opening,
           at(Token::Equal) ? "write '->', not '=' or '=>'" : "write: fun x -> value");
    auto body = parseBody("->", opening);
    return make<Expr>(
        spanFrom(opening.range),
        Lambda { .parameters = std::move(parameters), .type = std::move(type), .body = std::move(body) });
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
        failExpected(
            "'in'", "after", opening, "without 'in', a definition is a statement on a line of its own");
    return toExpression(std::move(item), BlockStyle::Layout);
}

} // namespace endo::frontend::syntax
