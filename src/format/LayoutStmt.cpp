// SPDX-License-Identifier: Apache-2.0
// Statements, declarations, types and patterns.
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
    /// The words behind `let`, in the order of the enumerations.
    constexpr auto VisibilityWords = std::to_array<std::string_view>({ "", "private ", "export " });
    constexpr auto KindWords = std::to_array<std::string_view>({ "", "mut ", "use ", "manual " });

    /// The words of the clauses, in the order of ClauseKind.
    constexpr auto ClauseWords =
        std::to_array<std::string_view>({ "requires ", "ensures ", "invariant ", "decreases " });

    /// The comments that switch formatting off and on again.
    constexpr auto FormatOff = std::string_view { "endo format off" };
    constexpr auto FormatOn = std::string_view { "endo format on" };

    /// @return Whether a comment says just this.
    [[nodiscard]] bool isDirective(Comment const& comment, std::string_view directive) noexcept
    {
        auto text = std::string_view { comment.text };
        text.remove_prefix(text.starts_with("//") ? 2 : 1);
        auto const first = text.find_first_not_of(" \t");
        return comment.form == CommentForm::Line && first != std::string_view::npos
               && text.substr(first, text.find_last_not_of(" \t") - first + 1) == directive;
    }

    template <typename Enum>
    [[nodiscard]] constexpr std::size_t indexOf(Enum value) noexcept
    {
        return static_cast<std::size_t>(value);
    }
} // namespace

std::size_t Layouter::startOffset(SourceRange const& range) const
{
    return _source.offsetOf(frontend::startOf(range));
}

std::size_t Layouter::endOffset(SourceRange const& range) const
{
    return _source.offsetOf(frontend::endOf(range));
}

std::string_view Layouter::slice(SourceRange const& range) const
{
    auto const start = startOffset(range);
    return std::string_view { _source.source() }.substr(start, endOffset(range) - start);
}

bool Layouter::startsWith(SourceRange const& range, std::string_view text) const
{
    return slice(range).starts_with(text);
}

std::size_t Layouter::sourceBehind(std::size_t offset) const
{
    auto const next = _source.source().find_first_not_of(" \t", offset);
    auto const isSeparator =
        next != std::string::npos && std::string_view { ";," }.contains(_source.source()[next]);
    return isSeparator ? next + 1 : offset;
}

void Layouter::verbatim(SourceRange const& range)
{
    comments(range);
    _out.write(slice(range));
    // What stands inside is part of the copy.
    _out.skipComments(endOffset(range));
}

std::string Layouter::run()
{
    if (_file.uses)
    {
        comments(_file.uses->range);
        effects(*_file.uses);
        _out.newline();
    }
    statements(_file.statements, true);
    return _out.finish();
}

bool Layouter::copyUnformatted(std::size_t start, std::size_t& skipUntilLine)
{
    auto const* const off = _out.nextComment();
    if (off == nullptr || !isDirective(*off, FormatOff)
        || _source.offsetOf(frontend::startOf(off->range)) >= start)
        return false;
    auto const on = std::ranges::find_if(_file.comments, [&](Comment const& comment) {
        return comment.range.line > off->range.line && isDirective(comment, FormatOn);
    });
    auto const last = on != _file.comments.end()
                          ? std::size_t { on->range.line }
                          : std::size_t { _source.positionAt(_source.source().size()).line };
    if (!_out.atLineStart())
        _out.newline();
    _out.copyLines(off->range.line, last);
    _out.skipComments(_source.offsetOf({ .line = static_cast<uint32_t>(last) + 1, .column = 1 }));
    skipUntilLine = last;
    return true;
}

void Layouter::statements(std::span<StmtPtr const> list, bool isTopLevel)
{
    auto skipUntilLine = std::size_t { 0 };
    auto wasLong = false;
    auto isFirst = true;
    for (auto const index: std::views::iota(std::size_t { 0 }, list.size()))
    {
        auto const& each = list[index];
        if (each->range.line <= skipUntilLine)
            continue;
        if (!isFirst && !_out.atLineStart())
            _out.newline();
        isFirst = false;
        auto const start = startOffset(each->range);
        if (copyUnformatted(start, skipUntilLine) && each->range.line <= skipUntilLine)
            continue;
        auto const mark = _out.lineCount();
        _out.commentsBefore(start);
        // An empty line in the source stays.
        auto const line = each->range.line;
        if (line > 1 && _source.line(line - 1).find_first_not_of(" \t") == std::string_view::npos)
            _out.blankLine();
        auto const own = _out.lineCount();
        // A statement that the formatter got wrong is copied as it is.
        if (isTopLevel && _kept.contains(index))
            verbatim(each->range);
        else
            statement(*each);
        _out.commentsBehind(sourceBehind(endOffset(each->range)));
        // At the top level, a definition on several lines stands apart.
        auto const isLong =
            isTopLevel && _out.lineCount() > own
            && (std::holds_alternative<Let>(each->node) || std::holds_alternative<TypeDecl>(each->node)
                || std::holds_alternative<ModuleDecl>(each->node)
                || std::holds_alternative<PropertyDecl>(each->node));
        if (isLong || wasLong)
            _out.separateAt(mark);
        wasLong = isLong;
    }
}

void Layouter::statement(Stmt const& statement)
{
    comments(statement.range);
    std::visit([this](auto const& node) { this->layout(node); }, statement.node);
}

void Layouter::effects(EffectList const& uses)
{
    _out.write("uses ");
    if (uses.effects.empty())
        _out.write("none");
    auto separator = std::string_view {};
    for (auto const& effect: uses.effects)
    {
        _out.write(separator);
        _out.write(effect.name);
        separator = ", ";
    }
}

void Layouter::layout(Let const& let)
{
    _out.write("let ");
    _out.write(VisibilityWords[indexOf(let.visibility)]);
    _out.write(KindWords[indexOf(let.kind)]);
    _out.write(let.recursion == Recursion::Recursive ? "rec " : "");
    binding(let.bindings.front());
    for (auto const& each: let.bindings | std::views::drop(1))
    {
        if (refuseFlat())
            return;
        _out.newline();
        _out.commentsBefore(startOffset(each.range));
        _out.write("and ");
        binding(each);
    }
}

void Layouter::clause(Clause const& clause)
{
    comments(clause.range);
    _out.write(ClauseWords[indexOf(clause.kind)]);
    head(*clause.condition);
}

void Layouter::binding(Binding const& definition)
{
    pattern(*definition.target);
    for (auto const& each: definition.parameters)
    {
        _out.write(" ");
        parameter(each);
    }
    annotation(definition.type);
    auto const& clauses = definition.clauses;
    if (!clauses.uses && clauses.conditions.empty())
    {
        _out.write(" =");
        body(*definition.body);
        return;
    }
    if (refuseFlat())
        return;
    _out.indent();
    if (clauses.uses)
    {
        _out.newline();
        comments(clauses.uses->range);
        effects(*clauses.uses);
    }
    for (auto const& each: clauses.conditions)
    {
        _out.newline();
        clause(each);
    }
    _out.dedent();
    _out.newline();
    _out.write("  =");
    body(*definition.body);
}

void Layouter::layout(PropertyDecl const& property)
{
    _out.write("let ");
    _out.write(VisibilityWords[indexOf(property.visibility)]);
    _out.write(property.name.name);
    if (refuseFlat())
        return;
    _out.indent();
    auto word = std::string_view { "with " };
    for (auto const& accessor: property.accessors)
    {
        _out.newline();
        _out.commentsBefore(startOffset(accessor.function.range));
        _out.write(word);
        binding(accessor.function);
        word = "and ";
    }
    _out.dedent();
}

void Layouter::layout(TypeDecl const& declaration)
{
    _out.write("type ");
    _out.write(declaration.name.name);
    if (!declaration.parameters.empty())
    {
        auto separator = std::string_view { "<" };
        for (auto const& each: declaration.parameters)
        {
            _out.write(separator);
            _out.write("'" + each.name);
            annotation(each.type);
            separator = ", ";
        }
        _out.write(">");
    }
    _out.write(" =");
    auto const condition = [&] {
        if (!declaration.condition)
            return;
        _out.write(" where ");
        head(*declaration.condition);
    };

    if (auto const* const alias = std::get_if<AliasDecl>(&declaration.definition))
    {
        _out.write(" ");
        type(*alias->type);
        condition();
        return;
    }
    if (auto const* const record = std::get_if<RecordDecl>(&declaration.definition))
    {
        auto const fieldList = [&](bool isFlat) {
            auto separator = std::string_view {};
            for (auto const& field: record->fields)
            {
                if (isFlat)
                {
                    _out.write(separator);
                }
                else
                {
                    _out.write(separator.empty() ? "" : ";");
                    _out.newline();
                    comments(field.range);
                }
                _out.write(field.name);
                _out.write(": ");
                type(*field.type);
                separator = "; ";
            }
        };
        auto const isFlat = attempt([&] {
            _out.write(" { ");
            fieldList(true);
            _out.write(" }");
        });
        if (!isFlat)
        {
            _out.write(" {");
            _out.indent();
            fieldList(false);
            _out.newline();
            _out.dedent();
            _out.write("}");
        }
        condition();
        return;
    }
    _out.indent();
    for (auto const& unionCase: std::get<UnionDecl>(declaration.definition).cases)
    {
        _out.newline();
        comments(unionCase.range);
        _out.write("| ");
        _out.write(unionCase.name.name);
        auto separator = std::string_view { " of " };
        for (auto const& part: unionCase.parts)
        {
            _out.write(separator);
            if (!part.name.empty())
                _out.write(part.name + ": ");
            innerType(*part.type);
            separator = " * ";
        }
    }
    _out.dedent();
    condition();
}

void Layouter::layout(ModuleDecl const& declaration)
{
    _out.write("module ");
    _out.write(declaration.name.name);
    _out.write(" =");
    indentedBody(*declaration.body);
}

void Layouter::layout(ImportStmt const& node)
{
    _out.write("import ");
    _out.write(node.module.name);
}

void Layouter::layout(OpenStmt const& node)
{
    _out.write("open ");
    _out.write(node.module.name);
    if (node.names.empty())
        return;
    auto separator = std::string_view { " with (" };
    for (auto const& name: node.names)
    {
        _out.write(separator);
        _out.write(name.name);
        separator = ", ";
    }
    _out.write(")");
}

void Layouter::loopBody(Clauses const& clauses, Expr const& body)
{
    if (refuseFlat())
        return;
    _out.indent();
    for (auto const& each: clauses.conditions)
    {
        _out.newline();
        clause(each);
    }
    _out.newline();
    lines(body);
    _out.dedent();
}

void Layouter::layout(While const& loop)
{
    _out.write("while ");
    head(*loop.condition);
    _out.write(" do");
    loopBody(loop.clauses, *loop.body);
}

void Layouter::layout(For const& loop)
{
    _out.write("for ");
    pattern(*loop.pattern);
    _out.write(" in ");
    head(*loop.source);
    _out.write(" do");
    loopBody(loop.clauses, *loop.body);
}

void Layouter::layout(Break const& /*node*/)
{
    _out.write("break");
}

void Layouter::layout(Continue const& /*node*/)
{
    _out.write("continue");
}

void Layouter::layout(Yield const& node)
{
    _out.write(node.kind == YieldKind::Sequence ? "yield! " : "yield ");
    expression(*node.value);
}

void Layouter::layout(Assert const& node)
{
    _out.write("assert ");
    head(*node.condition);
}

void Layouter::layout(Assume const& node)
{
    _out.write("assume ");
    head(*node.condition);
    _out.write(" because ");
    expression(*node.reason);
}

void Layouter::annotation(TypePtr const& annotated)
{
    if (!annotated)
        return;
    _out.write(": ");
    type(*annotated);
}

void Layouter::parameter(Parameter const& parameter)
{
    if (parameter.kind == ParameterKind::Variadic)
        _out.write("...");
    if (!parameter.type)
    {
        // With its parentheses, if it has some.
        auto written = slice(parameter.range);
        written.remove_prefix(parameter.kind == ParameterKind::Variadic ? 3 : 0);
        _out.write(written.substr(std::min(written.find_first_not_of(' '), written.size())));
        _out.skipComments(endOffset(parameter.range));
        return;
    }
    _out.write("(");
    pattern(*parameter.pattern);
    annotation(parameter.type);
    _out.write(")");
}

void Layouter::innerType(TypeExpr const& inner)
{
    // Inside of another type, a function type and a condition need parentheses.
    auto const needsParentheses = std::holds_alternative<FunctionType>(inner.node)
                                  || std::holds_alternative<ConditionedType>(inner.node);
    _out.write(needsParentheses ? "(" : "");
    type(inner);
    _out.write(needsParentheses ? ")" : "");
}

void Layouter::type(TypeExpr const& written)
{
    comments(written.range);
    if (auto const* const named = std::get_if<NamedType>(&written.node))
    {
        _out.write(named->name);
        if (named->arguments.empty())
            return;
        auto separator = std::string_view { "<" };
        for (auto const& each: named->arguments)
        {
            _out.write(separator);
            innerType(*each);
            separator = ", ";
        }
        _out.write(">");
    }
    else if (auto const* const tick = std::get_if<TickType>(&written.node))
    {
        _out.write("'" + tick->name);
    }
    else if (std::holds_alternative<UnitType>(written.node))
    {
        _out.write("()");
    }
    else if (auto const* const tuple = std::get_if<TupleType>(&written.node))
    {
        auto separator = std::string_view { "(" };
        for (auto const& each: tuple->elements)
        {
            _out.write(separator);
            innerType(*each);
            separator = ", ";
        }
        _out.write(")");
    }
    else if (auto const* const function = std::get_if<FunctionType>(&written.node))
    {
        for (auto const& each: function->parameters)
        {
            if (each.name.empty())
            {
                innerType(*each.type);
            }
            else
            {
                _out.write("(" + each.name + ": ");
                type(*each.type);
                _out.write(")");
            }
            _out.write(" -> ");
        }
        innerType(*function->result);
        if (function->uses)
        {
            _out.write(" ");
            effects(*function->uses);
        }
    }
    else if (auto const* const conditioned = std::get_if<ConditionedType>(&written.node))
    {
        innerType(*conditioned->base);
        _out.write(" where ");
        head(*conditioned->condition);
    }
    else if (auto const* const value = std::get_if<ValueArgument>(&written.node))
    {
        expression(*value->value);
    }
}

} // namespace endo::format
