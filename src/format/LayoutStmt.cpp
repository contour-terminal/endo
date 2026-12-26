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

std::size_t Layouter::wordOffset(std::string_view word, std::size_t from) const
{
    auto at = _source.source().find(word, from);
    // The word can also stand in a comment in front of it.
    auto const inComment = [&](std::size_t place) {
        auto const behind = std::ranges::upper_bound(
            _file.comments, place, {}, [&](Comment const& comment) { return startOffset(comment.range); });
        return behind != _file.comments.begin() && place < endOffset(std::prev(behind)->range);
    };
    while (at != std::string::npos && inComment(at))
        at = _source.source().find(word, at + 1);
    return std::min(at, _source.source().size());
}

void Layouter::commentsBeforeWord(std::string_view word, std::size_t from)
{
    _out.commentsBefore(wordOffset(word, from));
}

bool Layouter::mayFit(SourceRange const& range) const
{
    return _dense[endOffset(range)] - _dense[startOffset(range)] <= _lineWidth;
}

bool Layouter::mayBeFlat(SourceRange const& range) const
{
    return mayFit(range) && !_out.hasCommentBetween(startOffset(range), endOffset(range));
}

void Layouter::findRegions()
{
    auto const lastLine = std::size_t { _source.positionAt(_source.source().size()).line };
    auto isOpen = false;
    for (auto const& comment: _file.comments)
    {
        if (!isOpen && isDirective(comment, FormatOff))
        {
            _regions.push_back({ .off = comment.range.line, .on = lastLine });
            isOpen = true;
        }
        else if (isOpen && isDirective(comment, FormatOn))
        {
            _regions.back().on = comment.range.line;
            isOpen = false;
        }
    }
}

void Layouter::findStringLines(Stmt const& statement)
{
    auto const visit = [this](auto const& self, auto const& node) -> void {
        if constexpr (std::is_same_v<std::decay_t<decltype(node)>, Expr>)
        {
            if (std::holds_alternative<StringLit>(node.node)
                || std::holds_alternative<Interpolation>(node.node))
                for (auto const line: std::views::iota(node.range.line + 1, node.range.endLine + 1))
                    _stringLines.insert(line);
        }
        forEachChild(node, [&](auto const& child) { self(self, child); });
    };
    visit(visit, statement);
}

Layouter::Region const* Layouter::regionAt(std::size_t line) const
{
    auto const found = std::ranges::find_if(
        _regions, [line](Region const& region) { return region.off < line && line <= region.on; });
    return found == _regions.end() ? nullptr : &*found;
}

void Layouter::copyRegion(Region const& region, std::size_t line, std::size_t last)
{
    // What has been copied of the region already is not copied again.
    auto const first = region.off > std::max(_copiedUpTo, _verbatimUpTo) ? region.off : line;
    _out.newline();
    _out.commentsBefore(_source.offsetOf({ .line = static_cast<uint32_t>(first), .column = 1 }));
    if (first > 1
        && _source.line(static_cast<uint32_t>(first) - 1).find_first_not_of(" \t") == std::string_view::npos)
        _out.blankLine();
    // The lines move as far as the first one of code has to.
    auto const code = _source.line(static_cast<uint32_t>(line));
    auto const was = std::min(code.find_first_not_of(" \t"), code.size());
    auto const indentation = _out.indentation();
    for (auto const number: std::views::iota(first, last + 1))
    {
        auto const text = _source.line(static_cast<uint32_t>(number));
        auto const blanks = std::min(text.find_first_not_of(" \t"), text.size());
        if (_stringLines.contains(number) || blanks == text.size())
            _out.addLine(std::string { text });
        else
            _out.addLine(indentation + std::string { text.substr(std::min(blanks, was)) });
    }
    _out.skipComments(_source.offsetOf({ .line = static_cast<uint32_t>(last) + 1, .column = 1 }));
    _copiedUpTo = last;
}

std::string Layouter::run()
{
    findRegions();
    if (!_regions.empty())
        for (auto const& each: _file.statements)
            findStringLines(*each);
    if (_file.uses)
    {
        if (auto const* const region = regionAt(_file.uses->range.line))
        {
            copyRegion(*region,
                       _file.uses->range.line,
                       std::max<std::size_t>(region->on, _file.uses->range.endLine));
        }
        else
        {
            comments(_file.uses->range);
            effects(*_file.uses);
            _out.newline();
        }
    }
    if (_file.proof && _file.proof->range.line > _copiedUpTo)
    {
        auto const& place = _file.proof->range;
        if (auto const* const region = regionAt(place.line))
        {
            copyRegion(*region, place.line, std::max<std::size_t>(region->on, place.endLine));
        }
        else
        {
            comments(place);
            _out.write(_file.proof->wish == ProofWish::Required ? "requires proof" : "without proof");
            _out.newline();
        }
    }
    statements(_file.statements, true);
    return _out.finish();
}

void Layouter::statements(std::span<StmtPtr const> list, bool isTopLevel)
{
    auto wasLong = false;
    auto isFirst = true;
    for (auto const index: std::views::iota(std::size_t { 0 }, list.size()))
    {
        auto const& each = list[index];
        if (each->range.line <= _copiedUpTo)
            continue;
        if (!isFirst)
            _out.newline();
        isFirst = false;
        auto const start = startOffset(each->range);
        auto const mark = _out.lineCount();
        if (auto const* const region = regionAt(each->range.line))
        {
            // In a block, a region ends with it at the latest.
            auto last = region->on;
            if (!isTopLevel)
                last = std::min<std::size_t>(last, list.back()->range.endLine);
            for (auto const& later: list.subspan(index))
            {
                if (later->range.line > last)
                    break;
                last = std::max<std::size_t>(last, later->range.endLine);
            }
            copyRegion(*region, each->range.line, last);
            // No empty line goes into a region that was switched off inside a copied statement.
            if (wasLong && region->off > _verbatimUpTo)
                _out.separateAt(mark);
            wasLong = false;
            continue;
        }
        _out.commentsBefore(start);
        // An empty line in the source stays.
        auto const line = each->range.line;
        if (line > 1 && _source.line(line - 1).find_first_not_of(" \t") == std::string_view::npos)
            _out.blankLine();
        auto const own = _out.lineCount();
        // A statement that the formatter got wrong is copied as it is.
        auto const isKept = isTopLevel && _kept.contains(index);
        if (isKept)
        {
            verbatim(each->range);
            _verbatimUpTo = each->range.endLine;
        }
        else
        {
            statement(*each);
        }
        _out.commentsBehind(sourceBehind(endOffset(each->range)));
        // What is indented below a statement that is copied stays as it is, too.
        if (isKept)
            _out.copyCommentsBelow(sourceBehind(endOffset(each->range)), each->range.column + 1);
        // At the top level, a definition on several lines stands apart.
        auto const isLong =
            isTopLevel && (_out.lineCount() > own || (isKept && each->range.endLine > line))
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
        _out.write(effect.text());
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
        commentsBeforeWord("and", endOffset(let.bindings.front().range));
        _out.write("and ");
        binding(each);
    }
}

void Layouter::clause(Clause const& clause)
{
    comments(clause.range);
    auto const word = ClauseWords[indexOf(clause.kind)];
    // With a comment in it, a condition is laid out as a body is, which has a place for the comment.
    if (!_out.isTrying()
        && _out.hasCommentBetween(startOffset(clause.range), endOffset(clause.condition->range)))
    {
        _out.write(word.substr(0, word.size() - 1));
        body(*clause.condition);
        return;
    }
    _out.write(word);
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
    commentsBeforeWord("=",
                       clauses.conditions.empty() ? endOffset(clauses.uses->range)
                                                  : endOffset(clauses.conditions.back().range));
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
    if (declaration.collected)
        _out.write("gc ");
    else if (declaration.owned)
        _out.write("own ");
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
    if (declaration.closing)
    {
        _out.write(" closed by ");
        expression(*declaration.closing);
    }
    _out.write(" =");
    auto const condition = [&] {
        if (declaration.condition)
        {
            _out.write(" where ");
            head(*declaration.condition);
        }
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
                _out.write(field.changing ? "mut " : "");
                _out.write(field.name);
                _out.write(": ");
                type(*field.type);
                separator = "; ";
            }
        };
        auto const closing = wordOffset("}", endOffset(record->fields.back().type->range));
        auto const hasComment = _out.hasCommentBetween(startOffset(declaration.name.range), closing);
        auto const isFlat = !hasComment && attempt([&] {
            _out.write(" { ");
            fieldList(true);
            _out.write(" }");
        });
        if (!isFlat)
        {
            // A comment in front of the braces stays there, which puts them below the name.
            auto const opening = wordOffset("{", endOffset(declaration.name.range));
            auto const isBelow = _out.hasCommentBetween(startOffset(declaration.name.range), opening);
            if (isBelow)
            {
                _out.commentsBehind(sourceBehind(wordOffset("=", endOffset(declaration.name.range)) + 1));
                _out.indent();
                _out.newline();
                _out.commentsBefore(opening);
            }
            _out.write(isBelow ? "{" : " {");
            _out.indent();
            fieldList(false);
            _out.commentsBehind(sourceBehind(endOffset(record->fields.back().type->range)));
            _out.commentsBelow(sourceBehind(endOffset(record->fields.back().type->range)), 1);
            _out.newline();
            _out.dedent();
            _out.closer("}");
            if (isBelow)
                _out.dedent();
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
    _out.closer(")");
}

void Layouter::loopBody(Clauses const& clauses, Expr const& body)
{
    if (refuseFlat())
        return;
    // Without clauses in front of it, a block in braces stays behind `do`.
    if (clauses.conditions.empty() && !clauses.uses)
    {
        indentedBody(body);
        return;
    }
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
    _out.write(": ");
    passing(parameter.passing);
    type(*parameter.type);
    _out.write(")");
}

void Layouter::passing(Passing passing)
{
    if (passing != Passing::Look)
        _out.write(passing == Passing::Take ? "own " : "mut ");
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
                passing(each.passing);
                innerType(*each.type);
            }
            else
            {
                _out.write("(" + each.name + ": ");
                passing(each.passing);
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
