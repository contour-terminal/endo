// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <optional>
#include <string>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/check/CallArguments.hpp>
#include <frontend/check/EffectWalk.hpp>

/// Refs, and variables at the top level: which of them are shared state, and which only a way to compute
/// something.
///
/// Each one has a set in the graph, which goes wherever it is used. The set stays empty as long as all these
/// places are inside of the function that makes the ref. When one is not, the set gets the effect `state`,
/// and so do all places.
namespace endo::frontend
{

namespace
{
    using typedtree::Effect;
    using typedtree::EffectSet;
} // namespace

// {{{ Where refs are made

void EffectWalk::inBody(EffectNode body, std::function<ShapeId()> const& visit)
{
    _homes.push_back({ .body = body, .firstNode = _graph.nodeCount(), .cells = {} });
    auto result = PlainShape;
    within(body, [&] { result = visit(); });
    settle(result);
    _homes.pop_back();
}

EffectWalk::CellId EffectWalk::addCell(CauseKind kind, std::string name, Level level)
{
    auto const& home = _homes.back();
    auto const cell = CellId { _cells.size() };
    _cells.push_back({ .uses = _graph.addNode(),
                       .home = home.body,
                       .firstNode = home.firstNode,
                       .kind = kind,
                       .name = std::move(name),
                       .level = level });
    // At the prompt, every later line can use it.
    if (level == Level::Top && _file.resolved.kind == typedtree::FileKind::Session)
        share(cell);
    _homes.back().cells.push_back(cell);
    return cell;
}

syntax::Expr const* EffectWalk::contentOfNewRef(syntax::Expr const& expr) const
{
    if (auto const* const paren = std::get_if<syntax::Paren>(&expr.node))
        return contentOfNewRef(*paren->inner);
    auto const* const call = std::get_if<syntax::Call>(&expr.node);
    auto const* const target = call == nullptr ? nullptr : targetOf(call->callee->id);
    auto const* const builtin = target == nullptr ? nullptr : std::get_if<BuiltinRef>(target);
    if (builtin == nullptr || builtin->name != "ref")
        return nullptr;
    auto const arguments = argumentsOf(*call, std::nullopt);
    return arguments.size() == 1 ? arguments.front().get() : nullptr;
}

std::optional<std::pair<ShapeId, EffectWalk::CellId>> EffectWalk::newRef(syntax::Binding const& binding,
                                                                         syntax::Let const& let,
                                                                         Level level)
{
    auto const* const name = std::get_if<syntax::NamePattern>(&binding.target->node);
    auto const* const content = contentOfNewRef(*binding.body);
    auto const isPlain = let.kind == syntax::LetKind::Plain && let.recursion == syntax::Recursion::None;
    if (name == nullptr || content == nullptr || !isPlain)
        return std::nullopt;
    auto const value = walk(*content).shape;
    auto const held = _shapes.fresh(typeOf(content->id));
    _shapes.flow(value, held, content->range);
    auto const cell = addCell(CauseKind::Ref, name->name, level);
    // The top-level code of a module runs once, so what it makes is no effect.
    if (level == Level::Local || _file.resolved.kind != typedtree::FileKind::Module)
        useCell(cell, name->name, binding.target->range);
    return std::pair { _shapes.make(ShapeKind::Ref, { held }), cell };
}

void EffectWalk::defineVariable(typedtree::BindingId binding, syntax::Pattern const& pattern)
{
    auto const& name = _file.resolved.bindings[std::to_underlying(binding)].name;
    auto const cell = addCell(CauseKind::Variable, name, Level::Top);
    _topLevelCells.emplace(binding, cell);
    if (_file.resolved.kind == typedtree::FileKind::Script)
        useCell(cell, name, pattern.range);
}

// }}}
// {{{ Where they are used

std::optional<EffectWalk::CellId> EffectWalk::cellOf(Target const& target) const
{
    if (auto const* const local = std::get_if<LocalRef>(&target))
    {
        auto const known = _locals.find(local->local);
        return known == _locals.end() ? std::nullopt : known->second.cell;
    }
    auto const* const topLevel = std::get_if<TopLevelRef>(&target);
    auto const known = topLevel == nullptr ? _topLevelCells.end() : _topLevelCells.find(topLevel->binding);
    return known == _topLevelCells.end() ? std::nullopt : std::optional { known->second };
}

void EffectWalk::useCell(CellId cell, std::string name, SourceRange range)
{
    auto const& known = cellAt(cell);
    count(known.uses, known.kind, std::move(name), range);
    // A function at the top level can be called from anywhere.
    if (known.level == Level::Top && _definition)
        share(cell);
    if (known.home == _homes.front().body)
        _usedCells.insert(cell);
}

void EffectWalk::useRef(syntax::Expr const& ref)
{
    auto const* const target = targetOf(ref.id);
    if (auto const cell = target == nullptr ? std::nullopt : cellOf(*target))
        useCell(*cell, nameOf(ref), ref.range);
    else // Whoever gave it can see the change.
        countEffects({ Effect::State }, CauseKind::Ref, nameOf(ref), ref.range);
}

EffectSet EffectWalk::effectsOfTypeArguments(syntax::NodeId node)
{
    auto const arguments = _file.typeArguments.find(node);
    auto const isRead =
        arguments != _file.typeArguments.end()
        && std::ranges::any_of(arguments->second, [&](typedtree::TypeId type) { return holdsRef(type); });
    return isRead ? EffectSet { Effect::State } : EffectSet {};
}

void EffectWalk::useVariable(std::string name, SourceRange range, typedtree::BindingId binding)
{
    useCell(_topLevelCells.at(binding), std::move(name), range);
}

void EffectWalk::mention(syntax::NodeId node, Target const& target)
{
    if (_refInPlace == node)
        return;
    // The ref itself goes somewhere, and not only what is in it.
    if (auto const cell = cellOf(target); cell && cellAt(*cell).kind == CauseKind::Ref)
        share(*cell);
}

bool EffectWalk::isVariable(Target const& target) const
{
    auto const cell = std::holds_alternative<TopLevelRef>(target) ? cellOf(target) : std::nullopt;
    return cell && cellAt(*cell).kind == CauseKind::Variable;
}

// }}}
// {{{ What is shared

void EffectWalk::share(CellId cell)
{
    _graph.add(cellAt(cell).uses, { Effect::State });
}

bool EffectWalk::leavesHome(CellId cell, std::unordered_set<EffectNode> const& outside)
{
    auto const& known = cellAt(cell);
    auto leaves = false;
    auto seen = std::unordered_set { known.uses };
    auto todo = std::vector { known.uses };
    while (!todo.empty())
    {
        auto const node = todo.back();
        todo.pop_back();
        for (auto const id: _graph.edgesFrom(node))
        {
            auto const next = _graph.edge(id).to;
            if (next == known.home)
                continue;
            if (_graph.isFixed(next))
            {
                // What runs later cannot use a ref, even if nobody else has it.
                auto const* const limit = _shapes.limitOf(next);
                if (known.kind == CauseKind::Ref && limit != nullptr && limit->body)
                    _refsInBodies.emplace(id, known.name);
                else
                    leaves = true;
                continue;
            }
            // What was there before the function began belongs to what is around it, or is a parameter.
            if (std::to_underlying(next) < known.firstNode || outside.contains(next))
                leaves = true;
            else if (seen.insert(next).second)
                todo.push_back(next);
        }
    }
    return leaves;
}

std::unordered_set<EffectNode> EffectWalk::arrowsIn(ShapeId shape) const
{
    auto arrows = std::unordered_set<EffectNode> {};
    _shapes.forEachArrow(shape, ArrowPosition::Given, [&](EffectNode node, ArrowPosition /*position*/) {
        arrows.insert(node);
    });
    return arrows;
}

void EffectWalk::settle(ShapeId result)
{
    auto const& cells = _homes.back().cells;
    if (cells.empty())
        return;
    auto const outside = arrowsIn(result);
    for (auto const cell: cells)
        if (leavesHome(cell, outside))
            share(cell);
}

void EffectWalk::shareUsedIn(std::span<std::pair<syntax::Pattern const*, ShapeId> const> names)
{
    auto const used = std::exchange(_usedCells, {});
    if (used.empty())
        return;
    auto outside = std::unordered_set<EffectNode> {};
    for (auto const& [pattern, shape]: names)
        outside.merge(arrowsIn(shape));
    if (outside.empty())
        return;
    for (auto const cell: used)
        if (leavesHome(cell, outside))
            share(cell);
}

// }}}

} // namespace endo::frontend
