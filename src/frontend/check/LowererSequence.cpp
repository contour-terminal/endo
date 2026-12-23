// SPDX-License-Identifier: Apache-2.0
#include <utility>

#include <frontend/check/Lowerer.hpp>

/// What runs later, and comprehensions.
namespace endo::frontend
{

Lowerer::Deferred Lowerer::deferred(std::function<ExprId()> const& lowerBody)
{
    _body.frames.emplace_back();
    auto const result = lowerBody();
    auto inside = std::move(_body.frames.back());
    _body.frames.pop_back();
    _body.frames.back().notChecked.merge(inside.notChecked);
    return { .captures = { inside.captures.begin(), inside.captures.end() }, .body = result };
}

ExprId Lowerer::visit(syntax::Expr const& expr, syntax::Lazy const& node, Position /*position*/)
{
    auto [captures, body] = deferred([&] { return lower(*node.body); });
    return add(typedtree::LazyExpr { std::move(captures) }, typeOf(expr), expr.range, { body });
}

ExprId Lowerer::visit(syntax::Expr const& expr, syntax::Seq const& node, Position /*position*/)
{
    // The braces belong to the `seq`: the place of the body is that of its statements.
    auto [captures, body] = deferred([&] {
        auto const* const inside = std::get_if<syntax::Block>(&node.body->node);
        if (inside == nullptr || inside->statements.empty())
            return lower(*node.body);
        auto const last = inside->statements.back()->range;
        auto place = inside->statements.front()->range;
        place.endLine = last.endLine;
        place.endColumn = last.endColumn;
        return block(inside->statements, nullptr, place, _unit, Position::Inner);
    });
    return add(typedtree::SeqExpr { std::move(captures) }, typeOf(expr), expr.range, { body });
}

ExprId Lowerer::statement(syntax::Stmt const& statement, syntax::Yield const& node)
{
    auto const value = lower(*node.value);
    auto const kind = node.kind == syntax::YieldKind::Element
                          ? typedtree::ExprKind { typedtree::YieldExpr {} }
                          : typedtree::ExprKind { typedtree::YieldAllExpr {} };
    return add(kind, _unit, statement.range, { value });
}

ExprId Lowerer::visit(syntax::Expr const& expr, syntax::Comprehension const& node, Position position)
{
    // The elements are put in front of a list, which is turned around at the end. With loops in place of
    // `map` and `filter`, a `?` still leaves the function around it.
    auto const type = typeOf(expr);
    auto const range = expr.range;
    auto const empty = add(typedtree::ListExpr {}, type, range);
    auto const list = newLocal(type, true);
    auto const definition =
        add(typedtree::LetExpr { .local = list, .name = {}, .isMutable = true }, _unit, range, { empty });
    auto const loops = loopsOver(node.generators, range, [&] {
        auto const place = node.body->range;
        auto const element = lower(*node.body);
        auto const longer = add(typedtree::CaseExpr { "::" }, type, place, { element, localAt(list, place) });
        return add(typedtree::AssignExpr { LocalRef { list } }, _unit, place, { longer });
    });
    auto const element = typeAs<typedtree::ListType>(type)->element;
    auto const result = callBuiltin("reverse", { element }, { localAt(list, range) }, type, range, position);
    return add(typedtree::BlockExpr {}, type, range, { definition, loops, result });
}

ExprId Lowerer::loopsOver(std::span<syntax::Generator const> generators,
                          SourceRange place,
                          std::function<ExprId()> const& lowerBody)
{
    if (generators.empty())
        return lowerBody();
    auto const& [_, pattern, source, guard] = generators.front();
    auto const head = LoopHead { .pattern = *pattern, .source = *source, .bodyRange = place };
    return loopOver(head, place, [&] {
        auto const inner = generators.subspan(1);
        if (!guard)
            return loopsOver(inner, place, lowerBody);
        auto const condition = lower(*guard);
        auto const body = loopsOver(inner, place, lowerBody);
        return add(typedtree::IfExpr {}, _unit, guard->range, { condition, body, unitAt(guard->range) });
    });
}

} // namespace endo::frontend
