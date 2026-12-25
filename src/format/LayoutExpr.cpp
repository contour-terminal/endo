// SPDX-License-Identifier: Apache-2.0
// Expressions.
#include <algorithm>
#include <array>
#include <cstddef>
#include <ranges>
#include <variant>

#include <format/Layouter.hpp>

namespace endo::format
{

using namespace frontend::syntax;

namespace
{
    /// How an operator is written and laid out.
    struct OperatorStyle
    {
        std::string_view text; ///< As written.
        int chain;             ///< The operators of the same chain break together; 0 for one that does not.
    };

    /// In the order of BinaryOp.
    constexpr auto Operators = std::to_array<OperatorStyle>({
        { .text = "<-", .chain = 0 }, { .text = "|>", .chain = 1 }, { .text = ">>", .chain = 2 },
        { .text = "<<", .chain = 2 }, { .text = "||", .chain = 3 }, { .text = "&&", .chain = 4 },
        { .text = "::", .chain = 0 }, { .text = "@", .chain = 0 },  { .text = "==", .chain = 0 },
        { .text = "!=", .chain = 0 }, { .text = "<", .chain = 0 },  { .text = "<=", .chain = 0 },
        { .text = ">", .chain = 0 },  { .text = ">=", .chain = 0 }, { .text = "+", .chain = 0 },
        { .text = "-", .chain = 0 },  { .text = "*", .chain = 0 },  { .text = "/", .chain = 0 },
        { .text = "%", .chain = 0 },  { .text = "**", .chain = 0 }, { .text = "?|", .chain = 0 },
    });
    static_assert(Operators.size() == static_cast<std::size_t>(BinaryOp::Default) + 1);

    [[nodiscard]] OperatorStyle const& styleOf(BinaryOp op) noexcept
    {
        return Operators[static_cast<std::size_t>(op)];
    }

    /// @return Whether an operator behind an expression, on the same line or indented, would belong to the
    /// last
    ///         part of it: the last branch or arm, or the body of a function.
    [[nodiscard]] bool endsOpen(Expr const& expr) noexcept
    {
        if (auto const* const binary = std::get_if<Binary>(&expr.node))
            return endsOpen(*binary->right);
        if (auto const* const unary = std::get_if<Unary>(&expr.node))
            return unary->op != UnaryOp::Propagate && endsOpen(*unary->operand);
        return std::holds_alternative<If>(expr.node) || std::holds_alternative<Match>(expr.node)
               || std::holds_alternative<TryWith>(expr.node) || std::holds_alternative<TryFinally>(expr.node)
               || std::holds_alternative<LetIn>(expr.node) || std::holds_alternative<Lambda>(expr.node)
               || std::holds_alternative<Lazy>(expr.node);
    }

    /// @return Whether an expression cannot stand behind a `=`, `->` or the like on the same line.
    [[nodiscard]] bool needsOwnLine(Expr const& expr) noexcept
    {
        if (auto const* const conditional = std::get_if<If>(&expr.node))
            return conditional->otherwise != nullptr;
        if (auto const* const block = std::get_if<Block>(&expr.node))
            return block->statements.size() > 1;
        return std::holds_alternative<Match>(expr.node) || std::holds_alternative<TryWith>(expr.node)
               || std::holds_alternative<TryFinally>(expr.node) || std::holds_alternative<LetIn>(expr.node);
    }

    /// @return Whether a word behind an expression on the same line would be an argument of a command.
    [[nodiscard]] bool endsInCommand(Expr const& expr) noexcept
    {
        if (auto const* const block = std::get_if<Block>(&expr.node); block && !block->statements.empty())
        {
            auto const* const last = std::get_if<ExprStmt>(&block->statements.back()->node);
            return last != nullptr && endsInCommand(*last->expr);
        }
        if (auto const* const binary = std::get_if<Binary>(&expr.node))
            return endsInCommand(*binary->right);
        if (auto const* const conditional = std::get_if<If>(&expr.node))
            return endsInCommand(conditional->otherwise != nullptr ? *conditional->otherwise
                                                                   : *conditional->branches.back().body);
        if (auto const* const local = std::get_if<LetIn>(&expr.node))
            return endsInCommand(*local->body);
        if (auto const* const lambda = std::get_if<Lambda>(&expr.node))
            return endsInCommand(*lambda->body);
        return std::holds_alternative<CommandExpr>(expr.node);
    }

    /// @return Whether an expression is a block in braces.
    [[nodiscard]] bool isBraced(Expr const& expr) noexcept
    {
        auto const* const block = std::get_if<Block>(&expr.node);
        return block != nullptr && block->style == BlockStyle::Braces;
    }

    /// @return Whether an expression that does not fit starts on the line of what it belongs to.
    [[nodiscard]] bool opensOnSameLine(Expr const& expr) noexcept
    {
        // A brace opens on the line of the word in front of it, also behind `lazy`.
        if (isBraced(expr))
            return true;
        if (auto const* const delayed = std::get_if<Lazy>(&expr.node))
            return isBraced(*delayed->body);
        // A function with a last argument that opens so, such as `time fun () ->`.
        if (auto const* const call = std::get_if<Call>(&expr.node))
        {
            auto const& last = *call->arguments.back();
            return std::holds_alternative<Lambda>(last.node) || std::holds_alternative<List>(last.node)
                   || std::holds_alternative<Record>(last.node);
        }
        // A string can go over several lines itself.
        if (std::holds_alternative<StringLit>(expr.node) || std::holds_alternative<Interpolation>(expr.node))
            return true;
        return std::holds_alternative<List>(expr.node) || std::holds_alternative<Record>(expr.node)
               || std::holds_alternative<Update>(expr.node) || std::holds_alternative<Tuple>(expr.node)
               || std::holds_alternative<Lambda>(expr.node) || std::holds_alternative<Seq>(expr.node);
    }
} // namespace

void Layouter::expression(Expr const& expr)
{
    comments(expr.range);
    auto const render = [&] {
        std::visit([&](auto const& node) { this->layout(node, expr); }, expr.node);
    };
    if (!_out.isTrying())
    {
        // An `if` with an `else` that starts a line is always written on several.
        auto const* const conditional = std::get_if<If>(&expr.node);
        auto const isStatementIf = conditional != nullptr && conditional->otherwise && _out.atLineStart();
        if (!isStatementIf && mayBeFlat(expr.range) && attempt(render))
            return;
    }
    render();
}

void Layouter::head(Expr const& expr)
{
    if (!_out.isTrying() && attempt([&] { expression(expr); }, true))
        return;
    expression(expr);
}

void Layouter::indentedBody(Expr const& expr)
{
    if (refuseFlat())
        return;
    // A block in braces stays behind the word, such as `then` or `do`.
    if (isBraced(expr) && !_out.hasCommentBetween(0, startOffset(expr.range)))
    {
        _out.write(" ");
        expression(expr);
        return;
    }
    _out.newline();
    _out.indent();
    lines(expr);
    // A comment at the end of a block stays in it.
    _out.commentsBelow(sourceBehind(endOffset(expr.range)), expr.range.column);
    _out.dedent();
}

void Layouter::body(Expr const& expr)
{
    if (_out.isTrying())
    {
        if (needsOwnLine(expr) && !std::holds_alternative<If>(expr.node))
            _out.fail();
        _out.write(" ");
        expression(expr);
        return;
    }
    // A comment below, indented as far as the body, keeps the body on lines of its own.
    auto const isFollowed = _out.hasCommentBelow(endOffset(expr.range), expr.range.column);
    if (!needsOwnLine(expr) && !isFollowed && mayBeFlat(expr.range) && attempt([&] {
            _out.write(" ");
            expression(expr);
        }))
        return;
    if (opensOnSameLine(expr) && !_out.hasCommentBetween(0, startOffset(expr.range)))
    {
        _out.write(" ");
        expression(expr);
        return;
    }
    indentedBody(expr);
}

void Layouter::lines(Expr const& expr)
{
    auto const* const block = std::get_if<Block>(&expr.node);
    if (block != nullptr && block->style == BlockStyle::Layout)
        statements(block->statements, false);
    else
        expression(expr);
}

void Layouter::layout(Block const& node, Expr const& expr)
{
    if (node.style == BlockStyle::Layout)
    {
        // On one line it is the one statement.
        if (_out.isTrying() && node.statements.size() == 1)
            statement(*node.statements.front());
        else if (!refuseFlat())
            statements(node.statements, false);
        return;
    }
    // Braces that the author has put on several lines stay so.
    auto const isOneLine = expr.range.line == expr.range.endLine;
    if (_out.isTrying())
    {
        if (!isOneLine)
        {
            _out.fail();
            return;
        }
        _out.write("{ ");
        auto separator = std::string_view {};
        for (auto const& item: node.statements)
        {
            _out.write(separator);
            statement(*item);
            separator = "; ";
        }
        _out.write(" }");
        return;
    }
    _out.write("{");
    _out.newline();
    _out.indent();
    statements(node.statements, false);
    _out.newline();
    _out.commentsBefore(endOffset(expr.range));
    _out.dedent();
    _out.closer("}");
}

void Layouter::layout(NumberLit const& /*node*/, Expr const& expr)
{
    verbatim(expr.range);
}

void Layouter::layout(StringLit const& /*node*/, Expr const& expr)
{
    verbatim(expr.range);
}

void Layouter::layout(Interpolation const& /*node*/, Expr const& expr)
{
    verbatim(expr.range);
}

void Layouter::layout(BoolLit const& /*node*/, Expr const& expr)
{
    verbatim(expr.range);
}

void Layouter::layout(UnitLit const& /*node*/, Expr const& /*expr*/)
{
    _out.write("()");
}

void Layouter::layout(Name const& node, Expr const& /*expr*/)
{
    _out.write(node.name);
}

void Layouter::layout(BuiltinName const& node, Expr const& /*expr*/)
{
    _out.write(node.name);
}

void Layouter::layout(WordList const& node, Expr const& /*expr*/)
{
    auto isFirst = true;
    for (auto const& word: node.words)
    {
        if (!std::exchange(isFirst, false))
            _out.write(" ");
        argument(word);
    }
}

void Layouter::layout(ValueParameter const& node, Expr const& /*expr*/)
{
    _out.write("'" + node.name);
}

void Layouter::layout(ValueFulfils const& /*node*/, Expr const& /*expr*/)
{
    // The parser never makes it, so it is in no file that is formatted.
}

void Layouter::layout(Placeholder const& /*node*/, Expr const& /*expr*/)
{
    _out.write("_");
}

void Layouter::layout(Unreachable const& /*node*/, Expr const& /*expr*/)
{
    _out.write("unreachable");
}

void Layouter::layout(PlaceholderLambda const& node, Expr const& /*expr*/)
{
    expression(*node.body);
}

void Layouter::layout(Paren const& node, Expr const& expr)
{
    _out.write(node.lending ? "(mut " : "(");
    auto const* const block = std::get_if<Block>(&node.inner->node);
    if (block != nullptr && block->statements.size() > 1 && !refuseFlat())
    {
        indentedBody(*node.inner);
        _out.newline();
    }
    else
    {
        expression(*node.inner);
    }
    _out.commentsBefore(endOffset(expr.range));
    _out.closer(")");
}

void Layouter::elements(std::string_view open,
                        std::span<ExprPtr const> list,
                        std::string_view separator,
                        std::string_view close,
                        std::size_t end)
{
    _out.write(open);
    if (_out.isTrying())
    {
        auto between = std::string {};
        for (auto const& element: list)
        {
            _out.write(between);
            expression(*element);
            between = std::string { separator } + " ";
        }
        _out.write(close);
        return;
    }
    _out.newline();
    _out.indent();
    for (auto const index: std::views::iota(std::size_t { 0 }, list.size()))
    {
        comments(list[index]->range);
        expression(*list[index]);
        if (index + 1 < list.size())
            _out.write(separator);
        // The separator can stand between the element and its comment.
        _out.commentsBehind(sourceBehind(endOffset(list[index]->range)));
        _out.newline();
    }
    _out.commentsBefore(end);
    _out.dedent();
    _out.closer(close);
}

void Layouter::layout(Tuple const& node, Expr const& expr)
{
    // The parentheses are part of it, except for the subject of a `match`.
    if (startsWith(expr.range, "("))
    {
        elements("(", node.elements, ",", ")", endOffset(expr.range));
        return;
    }
    auto separator = std::string_view {};
    for (auto const& element: node.elements)
    {
        _out.write(separator);
        expression(*element);
        separator = ", ";
    }
}

void Layouter::layout(List const& node, Expr const& expr)
{
    elements(
        "[", node.elements, node.separator == ListSeparator::Comma ? "," : ";", "]", endOffset(expr.range));
}

void Layouter::layout(Range const& node, Expr const& /*expr*/)
{
    expression(*node.first);
    if (node.step)
    {
        _out.write("..");
        expression(*node.step);
    }
    _out.write("..");
    expression(*node.last);
}

void Layouter::layout(Comprehension const& node, Expr const& expr)
{
    _out.write("[");
    for (auto const& generator: node.generators)
    {
        _out.write("for ");
        pattern(*generator.pattern);
        _out.write(" in ");
        expression(*generator.source);
        if (generator.guard)
        {
            _out.write(" when ");
            head(*generator.guard);
        }
        _out.write(" -> ");
    }
    expression(*node.body);
    _out.commentsBefore(endOffset(expr.range));
    _out.closer("]");
}

void Layouter::fields(std::span<FieldInit const> list)
{
    auto const isFlat = _out.isTrying();
    auto separator = std::string_view {};
    auto end = std::size_t { 0 };
    for (auto const& field: list)
    {
        if (isFlat)
        {
            _out.write(separator);
        }
        else
        {
            _out.write(separator.empty() ? "" : ";");
            if (end != 0)
                _out.commentsBehind(sourceBehind(end));
            _out.newline();
            comments(field.range);
        }
        _out.write(field.name);
        if (field.form == FieldForm::WithValue)
        {
            _out.write(" =");
            body(*field.value);
        }
        separator = "; ";
        end = endOffset(field.range);
    }
    if (!isFlat && end != 0)
        _out.commentsBehind(sourceBehind(end));
}

void Layouter::layout(Record const& node, Expr const& expr)
{
    if (_out.isTrying())
    {
        _out.write("{ ");
        fields(node.fields);
        _out.write(" }");
        return;
    }
    _out.write("{");
    _out.indent();
    fields(node.fields);
    _out.newline();
    _out.commentsBefore(endOffset(expr.range));
    _out.dedent();
    _out.closer("}");
}

void Layouter::layout(Update const& node, Expr const& expr)
{
    _out.write("{ ");
    expression(*node.base);
    if (_out.isTrying())
    {
        _out.write(" with ");
        fields(node.fields);
        _out.write(" }");
        return;
    }
    _out.write(" with");
    _out.indent();
    fields(node.fields);
    _out.newline();
    _out.commentsBefore(endOffset(expr.range));
    _out.dedent();
    _out.closer("}");
}

void Layouter::layout(Unary const& node, Expr const& /*expr*/)
{
    if (node.op != UnaryOp::Propagate)
        _out.write(node.op == UnaryOp::Not ? "!" : "-");
    expression(*node.operand);
    if (node.op == UnaryOp::Propagate)
        _out.write("?");
}

void Layouter::layout(Binary const& node, Expr const& /*expr*/)
{
    auto const& style = styleOf(node.op);
    if (node.spacing == OperatorSpacing::TouchesRight)
    {
        expression(*node.left);
        _out.write(" -");
        expression(*node.right);
        return;
    }
    // An `if`, `match` or the like in front of an operator is only so if the operator starts a line in its
    // column; on the same line or indented, it would belong to the last part.
    auto const isBehindOpen = endsOpen(*node.left);
    if (isBehindOpen && refuseFlat())
        return;
    if ((style.chain != 0 || isBehindOpen) && !_out.isTrying())
    {
        // The left operands of the same chain, the outermost first.
        auto links = std::vector<Binary const*> { &node };
        auto const* first = node.left.get();
        while (auto const* const inner = std::get_if<Binary>(&first->node))
        {
            if (style.chain == 0 || styleOf(inner->op).chain != style.chain)
                break;
            links.push_back(inner);
            first = inner->left.get();
        }
        expression(*first);
        auto const isIndented = !endsOpen(*first);
        if (isIndented)
            _out.indent();
        for (auto const* const link: links | std::views::reverse)
        {
            _out.newline();
            comments(link->right->range);
            _out.write(styleOf(link->op).text);
            _out.write(" ");
            expression(*link->right);
        }
        if (isIndented)
            _out.dedent();
        return;
    }
    expression(*node.left);
    _out.write(" ");
    // `<>` means the same as `!=`, and stays.
    auto const gapStart = endOffset(node.left->range);
    auto const gap =
        std::string_view { _source.source() }.substr(gapStart, startOffset(node.right->range) - gapStart);
    _out.write(node.op == BinaryOp::NotEqual && gap.contains("<>") ? "<>" : style.text);
    _out.write(" ");
    expression(*node.right);
}

void Layouter::layout(Call const& node, Expr const& /*expr*/)
{
    expression(*node.callee);
    for (auto const& each: node.arguments)
    {
        _out.write(" ");
        expression(*each);
    }
}

void Layouter::layout(Index const& node, Expr const& /*expr*/)
{
    expression(*node.base);
    _out.write("[");
    expression(*node.index);
    _out.write("]");
}

void Layouter::layout(Field const& node, Expr const& /*expr*/)
{
    expression(*node.base);
    _out.write(node.access == FieldAccess::Optional ? "?." : ".");
    _out.write(node.name);
}

void Layouter::layout(Lambda const& node, Expr const& /*expr*/)
{
    _out.write("fun");
    for (auto const& each: node.parameters)
    {
        _out.write(" ");
        parameter(each);
    }
    annotation(node.type);
    _out.write(" ->");
    body(*node.body);
}

void Layouter::layout(If const& node, Expr const& /*expr*/)
{
    auto const branch = [&](Branch const& each, std::string_view word) {
        _out.write(word);
        _out.write(" ");
        head(*each.condition);
        _out.write(" then");
    };
    if (_out.isTrying())
    {
        // An `elif` or `else` behind a command would be one of its arguments.
        auto word = std::string_view { "if" };
        auto isBehindCommand = false;
        for (auto const& each: node.branches)
        {
            if (isBehindCommand)
                _out.fail();
            branch(each, word);
            body(*each.body);
            isBehindCommand = endsInCommand(*each.body);
            word = " elif";
        }
        if (node.otherwise)
        {
            if (isBehindCommand)
                _out.fail();
            _out.write(" else");
            body(*node.otherwise);
        }
        return;
    }

    auto const& first = node.branches.front();
    auto const isShort = [&](Expr const& value) {
        return !needsOwnLine(value) && !std::holds_alternative<Block>(value.node);
    };
    // `if c then a` and `else b` on two lines.
    if (node.branches.size() == 1 && node.otherwise && isShort(*first.body) && isShort(*node.otherwise)
        && attempt([&] {
               branch(first, "if");
               body(*first.body);
           }))
    {
        _out.newline();
        commentsBeforeWord("else", endOffset(first.body->range));
        _out.write("else");
        body(*node.otherwise);
        return;
    }
    if (!node.otherwise && node.branches.size() == 1)
    {
        branch(first, "if");
        body(*first.body);
        return;
    }

    auto word = std::string_view { "if" };
    for (auto const& each: node.branches)
    {
        if (word != "if")
        {
            _out.newline();
            _out.commentsBefore(startOffset(each.range));
        }
        // The last `elif` and the `else` take two lines if they are short, as an `if` alone does.
        auto const isShortEnd = &each == &node.branches.back() && word != "if" && node.otherwise
                                && isShort(*each.body) && isShort(*node.otherwise) && attempt([&] {
                                       branch(each, word);
                                       body(*each.body);
                                   });
        if (isShortEnd)
        {
            _out.newline();
            commentsBeforeWord("else", endOffset(each.body->range));
            _out.write("else");
            body(*node.otherwise);
            return;
        }
        branch(each, word);
        indentedBody(*each.body);
        word = "elif";
    }
    if (node.otherwise)
    {
        _out.newline();
        commentsBeforeWord("else", endOffset(node.branches.back().body->range));
        _out.write("else");
        indentedBody(*node.otherwise);
    }
}

void Layouter::arms(std::span<Arm const> list)
{
    for (auto const& arm: list)
    {
        _out.newline();
        comments(arm.range);
        _out.write("| ");
        pattern(*arm.pattern);
        if (arm.guard)
        {
            _out.write(" when ");
            head(*arm.guard);
        }
        _out.write(" ->");
        body(*arm.body);
    }
}

void Layouter::layout(Match const& node, Expr const& /*expr*/)
{
    if (refuseFlat())
        return;
    _out.write("match ");
    head(*node.subject);
    _out.write(" with");
    arms(node.arms);
}

void Layouter::layout(TryWith const& node, Expr const& /*expr*/)
{
    if (refuseFlat())
        return;
    auto const isOneLine = !needsOwnLine(*node.body) && !endsInCommand(*node.body) && attempt([&] {
        _out.write("try ");
        expression(*node.body);
        _out.write(" with");
    });
    if (!isOneLine)
    {
        _out.write("try");
        indentedBody(*node.body);
        _out.newline();
        commentsBeforeWord("with", endOffset(node.body->range));
        _out.write("with");
    }
    arms(node.arms);
}

void Layouter::layout(TryFinally const& node, Expr const& /*expr*/)
{
    if (refuseFlat())
        return;
    _out.write("try");
    indentedBody(*node.body);
    _out.newline();
    commentsBeforeWord("finally", endOffset(node.body->range));
    _out.write("finally");
    indentedBody(*node.cleanup);
}

void Layouter::layout(Lazy const& node, Expr const& /*expr*/)
{
    _out.write("lazy");
    body(*node.body);
}

void Layouter::layout(Seq const& node, Expr const& /*expr*/)
{
    _out.write("seq ");
    auto const* const block = std::get_if<Block>(&node.body->node);
    if (block != nullptr && block->statements.empty())
        _out.write("{}");
    else
        expression(*node.body);
}

void Layouter::layout(LetIn const& node, Expr const& /*expr*/)
{
    statement(*node.definition);
    _out.write(" in");
    if (_out.isTrying())
    {
        _out.write(" ");
        expression(*node.body);
        return;
    }
    indentedBody(*node.body);
}

} // namespace endo::format
