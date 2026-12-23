// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <ranges>
#include <string>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/check/RuleParts.hpp>
#include <frontend/check/UnionCases.hpp>

namespace endo::frontend
{

namespace
{
    /// The edges of a graph: for each node those that it leads to.
    using Edges = std::vector<std::vector<uint32_t>>;

    constexpr auto NoGroup = std::numeric_limits<uint32_t>::max();

    /// Follows the edges of a graph. This is no recursion, since a file can have thousands of types.
    /// @param edges The graph.
    /// @param start The first node.
    /// @param group The group of each node; those without one that can be reached get `number`.
    /// @param number The number of a group.
    /// @return The new members of the group, each one behind all others that it led to first.
    std::vector<uint32_t> reach(Edges const& edges,
                                uint32_t start,
                                std::vector<uint32_t>& group,
                                uint32_t number)
    {
        auto finished = std::vector<uint32_t> {};
        if (group[start] != NoGroup)
            return finished;
        group[start] = number;
        // Each node on the way with the number of its edges that were followed.
        auto way = std::vector { std::pair { start, std::size_t { 0 } } };
        while (!way.empty())
        {
            auto& [node, followed] = way.back();
            if (followed == edges[node].size())
            {
                finished.push_back(node);
                way.pop_back();
                continue;
            }
            auto const next = edges[node][followed++];
            if (std::exchange(group[next], group[next] == NoGroup ? number : group[next]) == NoGroup)
                way.emplace_back(next, 0);
        }
        return finished;
    }

    /// @return For each node a number that is the same for nodes that lead to each other (Kosaraju's
    /// algorithm).
    [[nodiscard]] std::vector<uint32_t> circlesOf(Edges const& edges)
    {
        auto backwards = Edges(edges.size());
        for (auto const node: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(edges.size())))
            for (auto const next: edges[node])
                backwards[next].push_back(node);

        auto isSeen = std::vector<uint32_t>(edges.size(), NoGroup);
        auto order = std::vector<uint32_t> {};
        for (auto const node: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(edges.size())))
            std::ranges::copy(reach(edges, node, isSeen, 0), std::back_inserter(order));

        auto groups = std::vector<uint32_t>(edges.size(), NoGroup);
        for (auto const node: order | std::views::reverse)
            std::ignore = reach(backwards, node, groups, node);
        return groups;
    }

    /// Finds the types that contain themselves in the argument of a function.
    ///
    /// What a type parameter stands for can get into an argument too: with `type Box<'a> = | Box of ('a ->
    /// i64)`, `Box<Knot>` has a `Knot` there. So there is a graph of places: from a place that is in an
    /// argument, the edges lead to others that then are as well.
    class RecursiveTypes
    {
      public:
        RecursiveTypes(ResolvedFile const& file, Reports& reports): _file { file }, _reports { reports } {}

        void check()
        {
            forEachType(_file.file.statements, [&](std::string const& name, syntax::TypeDecl const& type) {
                auto const number = static_cast<uint32_t>(_types.size());
                if (!_numbers.emplace(name, number).second)
                    return; // a repeated name, which has been reported
                _types.push_back(
                    { .declaration = &type, .firstParameter = addPlaces(type.parameters.size()) });
            });
            for (auto const number: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(_types.size())))
                std::visit(
                    [&](auto const& definition) {
                        syntax::forEachChild(definition,
                                             [&](auto const& child) { visit(child, number, Outside); });
                    },
                    _types[number].declaration->definition);
            report();
        }

      private:
        /// A place in a declaration, or a type parameter.
        using Place = uint32_t;

        /// The place that is in an argument from the start.
        static constexpr auto Argument = Place { 0 };
        /// The place of what a type holds itself. No edge leads to it.
        static constexpr auto Outside = Place { 1 };

        /// A type of the file.
        struct Type
        {
            syntax::TypeDecl const* declaration = nullptr;
            Place firstParameter = 0; ///< The place of its first type parameter; the others follow.
        };

        /// A type that another one mentions.
        struct Mention
        {
            uint32_t by = 0;   ///< The type that mentions it.
            uint32_t type = 0; ///< The type that is mentioned.
            Place place = 0;   ///< Where.
            SourceRange range;
        };

        /// @return The number of the first one.
        Place addPlaces(std::size_t count)
        {
            auto const first = static_cast<Place>(_places.size());
            _places.resize(_places.size() + count);
            return first;
        }

        // {{{ Reading the declarations

        void visit(syntax::TypeExpr const& type, uint32_t owner, Place place)
        {
            std::visit([&](auto const& node) { look(type, node, owner, place); }, type.node);
        }

        /// Conditions hold no values.
        void visit(syntax::Expr const& /*expr*/, uint32_t /*owner*/, Place /*place*/) {}

        void look(syntax::TypeExpr const& /*type*/,
                  syntax::FunctionType const& node,
                  uint32_t owner,
                  Place place)
        {
            for (auto const& parameter: node.parameters)
                visit(*parameter.type, owner, Argument);
            visit(*node.result, owner, place);
        }

        void look(syntax::TypeExpr const& /*type*/, syntax::TickType const& node, uint32_t owner, Place place)
        {
            auto const& parameters = _types[owner].declaration->parameters;
            auto const found = std::ranges::find(parameters, node.name, &syntax::TypeParameter::name);
            if (found != parameters.end())
                _places[place].push_back(_types[owner].firstParameter
                                         + static_cast<Place>(found - parameters.begin()));
        }

        void look(syntax::TypeExpr const& type, syntax::NamedType const& node, uint32_t owner, Place place)
        {
            auto const target = _file.targets.find(type.id);
            auto const* const ref =
                target == _file.targets.end() ? nullptr : std::get_if<TypeRef>(&target->second);
            auto const known =
                ref == nullptr || !ref->module.empty() ? _numbers.end() : _numbers.find(ref->name);
            if (known == _numbers.end())
            {
                // The types of the language hold what they are given. What an imported type does with it is
                // not known, so the worst is taken.
                auto const isImported =
                    ref != nullptr && !ref->module.empty() && ref->module != BuiltinModule;
                for (auto const& argument: node.arguments)
                    visit(*argument, owner, isImported ? Argument : place);
                return;
            }

            _mentions.push_back({ .by = owner, .type = known->second, .place = place, .range = type.range });
            auto const& mentioned = _types[known->second];
            auto const count = std::min(node.arguments.size(), mentioned.declaration->parameters.size());
            for (auto const index: std::views::iota(std::size_t { 0 }, count))
            {
                auto const inside = addPlaces(1);
                _places[place].push_back(inside);
                _places[mentioned.firstParameter + index].push_back(inside);
                visit(*node.arguments[index], owner, inside);
            }
        }

        /// Everything else holds its parts.
        template <typename Node>
        void look(syntax::TypeExpr const& /*type*/, Node const& node, uint32_t owner, Place place)
        {
            syntax::forEachChild(node, [&](auto const& child) { visit(child, owner, place); });
        }

        // }}}

        void report()
        {
            auto isInArgument = std::vector<uint32_t>(_places.size(), NoGroup);
            std::ignore = reach(_places, Argument, isInArgument, Argument);

            auto mentions = Edges(_types.size());
            for (auto const& mention: _mentions)
                mentions[mention.by].push_back(mention.type);
            auto const circles = circlesOf(mentions);

            // One error for each circle.
            auto isReported = std::vector<bool>(_types.size());
            for (auto const& mention: _mentions)
            {
                auto const circle = circles[mention.by];
                if (isInArgument[mention.place] == NoGroup || circle != circles[mention.type]
                    || isReported[circle])
                    continue;
                isReported[circle] = true;
                _reports.error(mention.range,
                               std::format("the type '{}' refers to itself in a function's argument",
                                           _types[mention.by].declaration->name.name),
                               "take the function out of the type, and write it as a definition of its own");
            }
        }

        ResolvedFile const& _file;
        Reports& _reports;
        std::vector<Type> _types;
        std::map<std::string, uint32_t, std::less<>> _numbers; ///< The types by their names.
        std::vector<Mention> _mentions;
        Edges _places = Edges(2); ///< For each place those that are in an argument if it is.
    };
} // namespace

void checkRecursiveTypes(RuleInput const& input, Reports& reports)
{
    RecursiveTypes { input.file.resolved, reports }.check();
}

} // namespace endo::frontend
