// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <ranges>
#include <vector>

#include <frontend/check/EffectGraph.hpp>

using namespace endo::frontend;
using endo::typedtree::Effect;
using endo::typedtree::EffectSet;

namespace
{

/// Adds nodes to a graph.
[[nodiscard]] std::vector<EffectNode> nodesIn(EffectGraph& graph, uint32_t count)
{
    return std::views::iota(uint32_t { 0 }, count)
           | std::views::transform([&](uint32_t /*index*/) { return graph.addNode(); })
           | std::ranges::to<std::vector>();
}

} // namespace

TEST_CASE("EffectGraph: effects go along the edges only", "[frontend][effects]")
{
    auto graph = EffectGraph {};
    auto const nodes = nodesIn(graph, 4);
    graph.connect({ .from = nodes[0], .to = nodes[1] });
    graph.connect({ .from = nodes[1], .to = nodes[2] });
    graph.connect({ .from = nodes[3], .to = nodes[2] });
    graph.add(nodes[0], { Effect::Net });
    graph.add(nodes[3], { Effect::Clock });
    graph.add(nodes[0], EffectUnknown { 7 });
    graph.solve();
    CHECK(graph.value(nodes[0]).declared == EffectSet { Effect::Net });
    CHECK(graph.value(nodes[1]).declared == EffectSet { Effect::Net });
    CHECK(graph.value(nodes[2]).declared == EffectSet { Effect::Net, Effect::Clock });
    CHECK(graph.value(nodes[2]).unknowns == std::vector { EffectUnknown { 7 } });
    CHECK(graph.value(nodes[3]).unknowns.empty());
}

TEST_CASE("EffectGraph: all sets of a circle are equal", "[frontend][effects]")
{
    auto graph = EffectGraph {};
    auto const nodes = nodesIn(graph, 3);
    for (auto const index: std::views::iota(uint32_t { 0 }, uint32_t { 3 }))
    {
        graph.connect({ .from = nodes[index], .to = nodes[(index + 1) % 3] });
        graph.add(nodes[index], EffectUnknown { 2 - index });
    }
    graph.add(nodes[1], { Effect::Env });
    graph.solve();
    for (auto const node: nodes)
    {
        CHECK(graph.value(node).real == EffectSet { Effect::Env });
        CHECK(graph.value(node).unknowns
              == std::vector { EffectUnknown { 0 }, EffectUnknown { 1 }, EffectUnknown { 2 } });
    }
}

TEST_CASE("EffectGraph: what is only kept brings state and what is not known", "[frontend][effects]")
{
    auto graph = EffectGraph {};
    auto const nodes = nodesIn(graph, 4);
    // A chain, whose last two are a circle.
    graph.connect({ .from = nodes[0], .to = nodes[1], .kind = EffectEdgeKind::Hold });
    graph.connect({ .from = nodes[1], .to = nodes[2] });
    graph.connect({ .from = nodes[2], .to = nodes[3], .kind = EffectEdgeKind::Hold });
    graph.connect({ .from = nodes[3], .to = nodes[2], .kind = EffectEdgeKind::Hold });
    graph.add(nodes[0], { Effect::State, Effect::Console });
    graph.add(nodes[0], EffectUnknown { 3 });
    graph.add(nodes[2], { Effect::Net });
    graph.solve();
    CHECK(graph.value(nodes[1]).declared == EffectSet { Effect::State });
    CHECK(graph.value(nodes[1]).real == EffectSet { Effect::State });
    CHECK(graph.value(nodes[1]).unknowns == std::vector { EffectUnknown { 3 } });
    CHECK(graph.value(nodes[2]).declared == EffectSet { Effect::State, Effect::Net });
    CHECK(graph.value(nodes[3]).declared == EffectSet { Effect::State });
    CHECK(graph.value(nodes[3]).unknowns == std::vector { EffectUnknown { 3 } });
    CHECK(graph.allOver(graph.edges().front()) == EffectSet { Effect::State });
}

TEST_CASE("EffectGraph: the shortest way tells the cause", "[frontend][effects]")
{
    auto graph = EffectGraph {};
    auto const nodes = nodesIn(graph, 4);
    graph.connect({ .from = nodes[0], .to = nodes[1], .place = 1 });
    graph.connect({ .from = nodes[1], .to = nodes[2], .place = 2 });
    graph.connect({ .from = nodes[2], .to = nodes[3], .place = 3 });
    graph.connect({ .from = nodes[0], .to = nodes[3], .place = 4 });
    graph.add(nodes[0], { Effect::Net });
    graph.solve();
    auto const first = graph.firstEdge(nodes[3], Effect::Net);
    REQUIRE(first.has_value());
    CHECK(graph.edge(*first).place == 4);
    CHECK_FALSE(graph.firstEdge(nodes[0], Effect::Net).has_value());
    CHECK_FALSE(graph.firstEdge(nodes[3], Effect::Clock).has_value());
}

TEST_CASE("EffectGraph: what is declared and what is real are apart", "[frontend][effects]")
{
    auto graph = EffectGraph {};
    auto const nodes = nodesIn(graph, 3);
    graph.connect({ .from = nodes[0], .to = nodes[1], .count = EffectCount::Real });
    graph.connect({ .from = nodes[1], .to = nodes[2] });
    graph.add(nodes[0], { Effect::Net });
    graph.add(nodes[0], EffectUnknown { 0 });
    graph.add(nodes[1], { Effect::Env }, EffectCount::Declared);
    graph.solve();
    CHECK(graph.value(nodes[2]).declared == EffectSet { Effect::Env });
    CHECK(graph.value(nodes[2]).real == EffectSet { Effect::Net });
    CHECK(graph.value(nodes[2]).unknowns.empty());
}

TEST_CASE("EffectGraph: a fixed set keeps its value", "[frontend][effects]")
{
    auto graph = EffectGraph {};
    auto const nodes = nodesIn(graph, 3);
    graph.connect({ .from = nodes[0], .to = nodes[1] });
    graph.connect({ .from = nodes[1], .to = nodes[2] });
    graph.add(nodes[0], { Effect::Net });
    graph.add(nodes[1], { Effect::Env });
    graph.fix(nodes[1]);
    graph.solve();
    CHECK(graph.value(nodes[1]).declared == EffectSet { Effect::Env });
    CHECK(graph.value(nodes[2]).declared == EffectSet { Effect::Env });
}

TEST_CASE("EffectGraph: edges can follow after a solution", "[frontend][effects]")
{
    auto graph = EffectGraph {};
    auto const nodes = nodesIn(graph, 3);
    graph.connect({ .from = nodes[0], .to = nodes[1] });
    graph.add(nodes[0], { Effect::Net });
    graph.solve();
    graph.connect({ .from = nodes[1], .to = nodes[2] });
    graph.solve();
    CHECK(graph.value(nodes[2]).declared == EffectSet { Effect::Net });
}

TEST_CASE("EffectGraph: a long row", "[frontend][effects]")
{
    constexpr auto Count = uint32_t { 100'000 };
    auto graph = EffectGraph {};
    auto const nodes = nodesIn(graph, Count);
    for (auto const index: std::views::iota(uint32_t { 1 }, Count))
        graph.connect({ .from = nodes[index - 1], .to = nodes[index] });
    graph.add(nodes[0], { Effect::Random });
    graph.solve();
    CHECK(graph.value(nodes.back()).declared == EffectSet { Effect::Random });
}
