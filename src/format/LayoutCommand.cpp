// SPDX-License-Identifier: Apache-2.0
// Commands.
#include <cstddef>
#include <ranges>
#include <string_view>
#include <variant>

#include <format/Layouter.hpp>

namespace endo::format
{

using namespace frontend::syntax;

void Layouter::argument(CommandArgument const& each)
{
    if (each.kind == ArgumentKind::Word || each.kind == ArgumentKind::Words)
    {
        verbatim(each.range);
        return;
    }
    if (each.kind == ArgumentKind::Splat)
        _out.write("...");
    expression(*each.value);
}

void Layouter::stage(Stage const& each)
{
    if (auto const* const function = std::get_if<FunctionStage>(&each))
    {
        expression(*function->function);
        return;
    }
    auto const& program = std::get<ProgramStage>(each);
    argument(program.program);

    // Arguments and redirects can stand between each other.
    auto next = program.redirects.begin();
    auto const redirectsBefore = [&](std::size_t offset) {
        for (; next != program.redirects.end() && startOffset(next->range) < offset; ++next)
        {
            _out.write(" ");
            if (next->target && next->target->kind != ArgumentKind::Word)
            {
                auto const start = startOffset(next->range);
                auto const written = std::string_view { _source.source() }.substr(
                    start, startOffset(next->target->range) - start);
                _out.write(written.substr(0, written.find_last_not_of(" \t") + 1));
                _out.write(" ");
                argument(*next->target);
            }
            else
            {
                verbatim(next->range);
            }
        }
    };
    for (auto const& word: program.arguments)
    {
        redirectsBefore(startOffset(word.range));
        _out.write(" ");
        argument(word);
    }
    redirectsBefore(_source.source().size() + 1);
}

void Layouter::layout(CommandExpr const& node, Expr const& expr)
{
    _out.write("& ");
    if (!node.env.empty() && !_out.isTrying()
        && _out.hasCommentBetween(startOffset(expr.range), endOffset(expr.range)))
    {
        // A comment in the block needs the variables on lines of their own.
        _out.write("{");
        _out.indent();
        auto from = startOffset(expr.range);
        for (auto const& variable: node.env)
        {
            _out.newline();
            commentsBeforeWord(variable.name, from);
            _out.write(variable.name);
            _out.write(" = ");
            expression(*variable.value);
            from = endOffset(variable.value->range);
            _out.commentsBehind(sourceBehind(from));
        }
        _out.newline();
        commentsBeforeWord("}", from);
        _out.dedent();
        _out.newline();
        _out.write("} ");
    }
    else if (!node.env.empty())
    {
        _out.write("{ ");
        auto separator = std::string_view {};
        for (auto const& variable: node.env)
        {
            _out.write(separator);
            _out.write(variable.name);
            _out.write(" = ");
            expression(*variable.value);
            separator = "; ";
        }
        _out.write(" } ");
    }
    stage(node.stages.front());
    if (node.stages.size() == 1)
        return;
    auto const isFlat = _out.isTrying();
    _out.indent();
    for (auto const& each: node.stages | std::views::drop(1))
    {
        if (isFlat)
            _out.write(" ");
        else
            _out.newline();
        _out.write("| ");
        stage(each);
    }
    _out.dedent();
}

} // namespace endo::format
