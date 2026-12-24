// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <iterator>

#include <frontend/check/EffectGraph.hpp>

namespace endo::frontend
{

namespace
{
    using typedtree::EffectSet;

    [[nodiscard]] constexpr bool includes(EffectCount count, EffectCount part) noexcept
    {
        return (std::to_underlying(count) & std::to_underlying(part)) != 0;
    }
} // namespace

EffectNode EffectGraph::addNode()
{
    _nodes.emplace_back();
    return EffectNode { static_cast<uint32_t>(_nodes.size() - 1) };
}

void EffectGraph::wait(EffectNode node)
{
    if (!std::exchange(at(node).isWaiting, true))
        _waiting.push_back(node);
}

void EffectGraph::add(EffectNode node, EffectSet effects, EffectCount count)
{
    auto& value = at(node).value;
    if (includes(count, EffectCount::Declared))
        value.declared = value.declared | effects;
    if (includes(count, EffectCount::Real))
        value.real = value.real | effects;
    wait(node);
}

void EffectGraph::add(EffectNode node, EffectUnknown unknown)
{
    auto& unknowns = at(node).value.unknowns;
    auto const place = std::ranges::lower_bound(unknowns, unknown);
    if (place != unknowns.end() && *place == unknown)
        return;
    unknowns.insert(place, unknown);
    wait(node);
}

void EffectGraph::fix(EffectNode node)
{
    at(node).isFixed = true;
}

void EffectGraph::connect(EffectEdge edge)
{
    if (edge.from == edge.to)
        return;
    auto const id = EffectEdgeId { static_cast<uint32_t>(_edges.size()) };
    _edges.push_back(edge);
    at(edge.from).edges.push_back(id);
    wait(edge.from);
}

void EffectGraph::pass(EffectEdgeId id)
{
    auto const& next = edge(id);
    auto const& from = at(next.from).value;
    auto& to = at(next.to);
    if (to.isFixed && next.kind != EffectEdgeKind::Grant)
        return;
    auto const isDeclared = includes(next.count, EffectCount::Declared);
    auto const declared = isDeclared ? from.declared - to.value.declared : EffectSet {};
    auto const given = next.kind == EffectEdgeKind::Undeclared
                           ? from.real - typedtree::withImplied(from.declared)
                           : from.real;
    auto const real = includes(next.count, EffectCount::Real) ? given - to.value.real : EffectSet {};
    auto const added = (declared | real) - to.value.all();
    auto const passesUnknowns = isDeclared || next.count == EffectCount::RealAndUnknown;
    auto const areUnknownsMissing =
        passesUnknowns && !std::ranges::includes(to.value.unknowns, from.unknowns);
    if (declared.empty() && real.empty() && !areUnknownsMissing)
        return;

    for (auto const& info: typedtree::EffectInfos)
        if (added.contains(info.effect))
            to.firstEdges.at(std::to_underlying(info.effect)) = std::to_underlying(id) + 1;
    to.value.declared = to.value.declared | declared;
    to.value.real = to.value.real | real;
    if (areUnknownsMissing)
    {
        auto all = std::vector<EffectUnknown> {};
        std::ranges::set_union(to.value.unknowns, from.unknowns, std::back_inserter(all));
        to.value.unknowns = std::move(all);
    }
    wait(next.to);
}

void EffectGraph::solve()
{
    while (!_waiting.empty())
    {
        auto const node = _waiting.front();
        _waiting.pop_front();
        at(node).isWaiting = false;
        for (auto const id: at(node).edges)
            pass(id);
    }
}

std::optional<EffectEdgeId> EffectGraph::firstEdge(EffectNode node, typedtree::Effect effect) const
{
    auto const known = at(node).firstEdges.at(std::to_underlying(effect));
    return known == 0 ? std::nullopt : std::optional { EffectEdgeId { known - 1 } };
}

} // namespace endo::frontend
