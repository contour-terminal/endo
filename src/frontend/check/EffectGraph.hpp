// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include <typedtree/Effects.hpp>

/// @file EffectGraph.hpp
/// Sets of effects of which some are contained in others.

namespace endo::frontend
{

/// A set in an EffectGraph.
enum class EffectNode : uint32_t
{
};

/// Something whose effects are not known: a parameter of a definition. What it stands for is up to the user
/// of the graph.
enum class EffectUnknown : uint32_t
{
};

/// An edge of an EffectGraph.
enum class EffectEdgeId : uint32_t
{
};

/// Which effects an edge or a start is about. A graph solves both at once.
enum class EffectCount : uint8_t
{
    Declared = 0b001, ///< Those that callers count: what a definition declares hides what it does. What is
                      ///< not known counts like these.
    Real = 0b010,     ///< Those that the definitions of the file really have.
    Both = 0b011,     ///< Both.
    /// The real ones and what is not known: a declaration cannot hide the latter.
    RealAndUnknown = 0b110,
};

/// Why a set is contained in another one.
enum class EffectEdgeKind : uint8_t
{
    Flow,  ///< A function goes from one place to another.
    Call,  ///< Something is done.
    Grant, ///< What a set may have grows. Only this passes something into a fixed set.
    /// What `from` really has although it does not declare it: such effects go on where a fixed set stops all
    /// others.
    Undeclared,
    Hold, ///< Something is kept, but not run: only HeldEffects and what is not known go on.
};

/// What a function has because of something that it only keeps. Whoever has the function can reach the refs.
inline constexpr auto HeldEffects = typedtree::EffectSet { typedtree::Effect::State };

/// `from` is contained in `to`.
struct EffectEdge
{
    EffectNode from {};                      ///< The smaller set.
    EffectNode to {};                        ///< The larger set.
    EffectEdgeKind kind {};                  ///< Why it is so.
    EffectCount count { EffectCount::Both }; ///< Which effects it is about.
    uint32_t place {};                       ///< What the user of the graph knows about it.
};

/// What a set contains.
struct EffectValue
{
    typedtree::EffectSet declared;       ///< The effects that callers count.
    typedtree::EffectSet real;           ///< The effects that there really are.
    std::vector<EffectUnknown> unknowns; ///< Whose effects it has as well, ascending.

    /// @return The effects of both kinds.
    [[nodiscard]] typedtree::EffectSet all() const noexcept { return declared | real; }
};

/// Finds the smallest sets for which all edges hold. Edges can still be added after solve(), which then only
/// looks at what is new.
class EffectGraph
{
  public:
    /// @return A new set, which is empty.
    [[nodiscard]] EffectNode addNode();

    /// @return How many sets there are. Later ones have larger numbers.
    [[nodiscard]] uint32_t nodeCount() const noexcept { return static_cast<uint32_t>(_nodes.size()); }

    /// Puts effects into a set.
    void add(EffectNode node, typedtree::EffectSet effects, EffectCount count = EffectCount::Both);

    /// Puts something whose effects are not known into a set.
    void add(EffectNode node, EffectUnknown unknown);

    /// Makes a set keep what add() has put into it, and what edges of the kind Grant bring. Any other edge to
    /// it passes nothing on, but whether it holds can be asked with value().
    void fix(EffectNode node);

    /// @return Whether fix() was called for a set.
    [[nodiscard]] bool isFixed(EffectNode node) const { return at(node).isFixed; }

    /// Adds an edge.
    void connect(EffectEdge edge);

    /// Makes all edges hold.
    void solve();

    /// @return What a set contains, as of the last solve().
    [[nodiscard]] EffectValue const& value(EffectNode node) const { return at(node).value; }

    /// @return What an edge can bring of the set where it starts, as of the last solve().
    [[nodiscard]] typedtree::EffectSet declaredOver(EffectEdge const& edge) const;
    /// @return The same with the effects of both kinds.
    [[nodiscard]] typedtree::EffectSet allOver(EffectEdge const& edge) const;

    /// @return The edge that brought an effect into a set first, on one of the shortest ways; nothing if
    /// add()
    ///         has put it there.
    [[nodiscard]] std::optional<EffectEdgeId> firstEdge(EffectNode node, typedtree::Effect effect) const;

    /// @return All edges, in the order in which they were added. An EffectEdgeId is an index in there.
    [[nodiscard]] std::span<EffectEdge const> edges() const noexcept { return _edges; }

    /// @return An edge.
    [[nodiscard]] EffectEdge const& edge(EffectEdgeId id) const { return _edges[std::to_underlying(id)]; }

    /// @return The edges that start at a set.
    [[nodiscard]] std::span<EffectEdgeId const> edgesFrom(EffectNode node) const { return at(node).edges; }

  private:
    /// For each effect the edge that brought it, counted from 1; 0 if there is none.
    using FirstEdges = std::array<uint32_t, typedtree::EffectInfos.size()>;

    struct Node
    {
        EffectValue value;
        std::vector<EffectEdgeId> edges;
        FirstEdges firstEdges {};
        bool isFixed = false;
        bool isWaiting = false; ///< Whether it is in `_waiting`.
    };

    [[nodiscard]] Node const& at(EffectNode node) const { return _nodes[std::to_underlying(node)]; }

    [[nodiscard]] Node& at(EffectNode node) { return _nodes[std::to_underlying(node)]; }

    void wait(EffectNode node);
    void pass(EffectEdgeId id);

    std::vector<Node> _nodes;
    std::vector<EffectEdge> _edges;
    std::deque<EffectNode> _waiting; ///< The sets whose edges have to be looked at.
};

} // namespace endo::frontend
