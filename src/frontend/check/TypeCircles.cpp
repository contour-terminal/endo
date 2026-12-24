// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/check/HeldTypes.hpp>
#include <frontend/check/TypeCircles.hpp>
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

    /// Finds the types that lead back to themselves through the argument of a function or the content of a
    /// `ref`: the inside.
    ///
    /// What a type parameter stands for can get there too: with `type Box<'a> = | Box of ('a -> i64)`,
    /// `Box<Knot>` has a `Knot` in an argument. So there is a graph of places: from a place that is inside,
    /// the edges lead to others that then are as well.
    class CircleFinder
    {
      public:
        CircleFinder(RuleInput const& input, CircleThrough through):
            _file { input.file.resolved }, _imported { input.imported }, _through { through }
        {
        }

        [[nodiscard]] TypeCircles find()
        {
            forEachType(_file.file.statements, [&](std::string const& name, syntax::TypeDecl const& type) {
                auto const number = static_cast<uint32_t>(_types.size());
                // A repeated name has been reported.
                if (!addType({ .module = {}, .name = name }, type.parameters.size()))
                    return;
                _types[number].declaration = &type;
                _result.types.push_back(&type);
            });
            auto const ownTypes = static_cast<uint32_t>(_types.size());
            addImported();
            for (auto const number: std::views::iota(uint32_t { 0 }, ownTypes))
                readOwn(number);
            addCircles();
            return std::move(_result);
        }

      private:
        /// A place in a declaration, or a type parameter.
        using Place = uint32_t;

        /// The place that is inside from the start.
        static constexpr auto Inside = Place { 0 };
        /// The place of what a type holds itself. No edge leads to it.
        static constexpr auto Outside = Place { 1 };

        /// A type of the file or of another module.
        struct Type
        {
            syntax::TypeDecl const* declaration = nullptr; ///< Null for a type of another module.
            Place firstParameter = 0; ///< The place of its first type parameter; the others follow.
            std::size_t parameters = 0;
            std::span<ParameterKind const> kinds; ///< For a type of another module: what they stand for.
        };

        /// A type of another module of which nothing is known but its parameters.
        struct Unknown
        {
            Type const* type = nullptr;
            TypeRef name;
        };

        /// A type that another one mentions.
        struct Mention
        {
            uint32_t by = 0;   ///< The type that mentions it.
            uint32_t type = 0; ///< The type that is mentioned.
            Place place = 0;   ///< Where.
            SourceRange range;
            std::string_view part; ///< The field or case around it; empty in an alias.
        };

        /// @return The number of the first one.
        Place addPlaces(std::size_t count)
        {
            auto const first = static_cast<Place>(_places.size());
            _places.resize(_places.size() + count);
            return first;
        }

        /// @return Whether the name is new.
        bool addType(TypeRef name, std::size_t parameters)
        {
            if (!_numbers.emplace(std::move(name), static_cast<uint32_t>(_types.size())).second)
                return false;
            _types.push_back({ .declaration = nullptr,
                               .firstParameter = addPlaces(parameters),
                               .parameters = parameters });
            return true;
        }

        /// Adds what a type is given for a parameter.
        /// @param place The place of the type.
        /// @return The place of the argument.
        Place addArgument(Place place, Place parameter)
        {
            auto const inside = addPlaces(1);
            _places[place].push_back(inside);
            _places[parameter].push_back(inside);
            return inside;
        }

        // {{{ Types of other modules. None of them can mention a type of this file, so only what they do with
        // their parameters counts.

        void addImported()
        {
            auto const modules = reachableModules(_imported);
            for (auto const* const module: modules)
                for (auto const& [name, type]: module->types)
                    if (addType({ .module = module->name, .name = name }, type.parameters.size()))
                        _types.back().kinds = type.parameters;
            for (auto const* const module: modules)
                for (auto const& [name, type]: module->types)
                {
                    auto full = TypeRef { .module = module->name, .name = name };
                    auto const& known = _types[_numbers.at(full)];
                    auto const isKnown = type.parts && readImported(known, *type.parts);
                    // What is not known counts as all.
                    if (!isKnown && _through == CircleThrough::RefContent)
                        _unknown.push_back({ .type = &known, .name = std::move(full) });
                }
        }

        /// @return Whether all parts are known.
        bool readImported(Type const& type, TypeParts const& parts)
        {
            auto isKnown = true;
            auto const read = [&](std::optional<Scheme> const& part) {
                if (part)
                    readPart(type, *part);
                isKnown = isKnown && part.has_value();
            };
            auto const readAll = [&](std::vector<TypePart> const& all) {
                for (auto const& part: all)
                    read(part.type);
            };
            auto const& definition = parts.definition;
            if (auto const* const fields = std::get_if<std::vector<TypePart>>(&definition))
                readAll(*fields);
            else if (auto const* const cases = std::get_if<std::vector<CaseParts>>(&definition))
                for (auto const& each: *cases)
                    readAll(each.parts);
            else
                read(std::get<ConversionParts>(definition).base);
            return isKnown;
        }

        /// @param part The type of a function that takes the whole and returns the part.
        void readPart(Type const& type, Scheme const& part)
        {
            auto const* const function = std::get_if<typedtree::FunctionType>(&part.types[part.type]);
            auto const* const whole =
                function == nullptr ? nullptr
                                    : std::get_if<typedtree::NamedType>(&part.types[function->parameter]);
            if (whole == nullptr)
                return;
            // What each type variable of the part stands for.
            auto variables = std::map<uint32_t, Place> {};
            for (auto const& [argument, place]: std::views::zip(whole->arguments, placesOf(type)))
                if (auto const* const variable = std::get_if<typedtree::TypeVariable>(&part.types[argument]))
                    variables.emplace(variable->index, place);
            visit(part.types, function->result, variables, Outside);
        }

        /// @return The places of the parameters that stand for a type. The types of a program have no
        ///         arguments for the others.
        [[nodiscard]] static std::vector<Place> placesOf(Type const& type)
        {
            auto places = std::vector<Place> {};
            for (auto const& [index, kind]: std::views::zip(std::views::iota(Place { 0 }), type.kinds))
                if (kind == ParameterKind::Type)
                    places.push_back(type.firstParameter + index);
            return places;
        }

        void visit(typedtree::TypeTable const& types,
                   typedtree::TypeId id,
                   std::map<uint32_t, Place> const& variables,
                   Place place)
        {
            auto const& type = types[id];
            if (auto const* const variable = std::get_if<typedtree::TypeVariable>(&type))
            {
                if (auto const found = variables.find(variable->index); found != variables.end())
                    _places[place].push_back(found->second);
                return;
            }
            if (auto const* const ref = std::get_if<typedtree::RefType>(&type);
                ref != nullptr && _through == CircleThrough::RefContent)
            {
                visit(types, ref->value, variables, Inside);
                return;
            }
            if (auto const* const function = std::get_if<typedtree::FunctionType>(&type))
            {
                // A function does not hold what it takes and returns, and a `ref` can hold no function.
                if (_through == CircleThrough::RefContent)
                    return;
                visit(types, function->parameter, variables, Inside);
                visit(types, function->result, variables, place);
                return;
            }
            if (auto const* const named = std::get_if<typedtree::NamedType>(&type))
            {
                auto const known = _numbers.find({ .module = named->module, .name = named->name });
                if (known != _numbers.end())
                {
                    for (auto const& [argument, parameter]:
                         std::views::zip(named->arguments, placesOf(_types[known->second])))
                        visit(types, argument, variables, addArgument(place, parameter));
                    return;
                }
            }
            for (auto const part: partsOf(type))
                visit(types, part, variables, place);
        }

        // }}}
        // {{{ Reading the declarations of the file

        void readOwn(uint32_t owner)
        {
            auto const& definition = _types[owner].declaration->definition;
            auto const readAll = [&](std::span<syntax::FieldDecl const> parts) {
                for (auto const& part: parts)
                    visit(*part.type, owner, Outside);
            };
            _part = {};
            if (auto const* const record = std::get_if<syntax::RecordDecl>(&definition))
                for (auto const& field: record->fields)
                {
                    _part = field.name;
                    visit(*field.type, owner, Outside);
                }
            else if (auto const* const cases = std::get_if<syntax::UnionDecl>(&definition))
                for (auto const& each: cases->cases)
                {
                    _part = each.name.name;
                    readAll(each.parts);
                }
            else
                visit(*std::get<syntax::AliasDecl>(definition).type, owner, Outside);
        }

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
            if (_through == CircleThrough::RefContent)
                return;
            for (auto const& parameter: node.parameters)
                visit(*parameter.type, owner, Inside);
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
            if (ref == nullptr)
                _result.isComplete = false;
            auto const known = ref == nullptr ? _numbers.end() : _numbers.find(*ref);
            if (known == _numbers.end())
            {
                // The types of the language hold what they are given.
                auto const isRef = _through == CircleThrough::RefContent && ref != nullptr
                                   && ref->module == BuiltinModule && ref->name == "ref";
                for (auto const& argument: node.arguments)
                    visit(*argument, owner, isRef ? Inside : place);
                return;
            }

            auto const& mentioned = _types[known->second];
            if (mentioned.declaration != nullptr)
                _mentions.push_back({ .by = owner,
                                      .type = known->second,
                                      .place = place,
                                      .range = type.range,
                                      .part = _part });
            auto const count = std::min(node.arguments.size(), mentioned.parameters);
            for (auto const index: std::views::iota(std::size_t { 0 }, count))
                visit(*node.arguments[index],
                      owner,
                      addArgument(place, mentioned.firstParameter + static_cast<Place>(index)));
        }

        /// Everything else holds its parts.
        template <typename Node>
        void look(syntax::TypeExpr const& /*type*/, Node const& node, uint32_t owner, Place place)
        {
            syntax::forEachChild(node, [&](auto const& child) { visit(child, owner, place); });
        }

        // }}}

        void addCircles()
        {
            // What leads inside for certain comes first; then what does through each unknown type.
            auto inside = std::vector<uint32_t>(_places.size(), NoGroup);
            std::ignore = reach(_places, Inside, inside, Certain);
            for (auto const& [index, unknown]: std::views::zip(std::views::iota(uint32_t { 0 }), _unknown))
                for (auto const parameter: placesOf(*unknown.type))
                    std::ignore = reach(_places, parameter, inside, index);

            auto edges = Edges(_types.size());
            for (auto const& mention: _mentions)
                edges[mention.by].push_back(mention.type);
            auto const groups = circlesOf(edges);
            auto const staysIn = [&](Mention const& mention) {
                return groups[mention.by] == groups[mention.type];
            };

            // The index of each group that is a circle of the kind that was asked for.
            auto circleOf = std::map<uint32_t, std::size_t> {};
            for (auto const& mention: _mentions)
            {
                auto const how = inside[mention.place];
                if (how == NoGroup || !staysIn(mention))
                    continue;
                auto const [found, isNew] = circleOf.try_emplace(groups[mention.by], _result.circles.size());
                if (isNew)
                    _result.circles.emplace_back();
                auto& circle = _result.circles[found->second];
                if (!isNew && (how != Certain || !circle.unknown))
                    continue;
                circle.by = _types[mention.by].declaration;
                circle.range = mention.range;
                circle.unknown = how == Certain ? std::nullopt : std::optional { _unknown[how].name };
            }

            // The mentions stand in the order of the types.
            for (auto const& mention: _mentions)
            {
                auto const found = circleOf.find(groups[mention.by]);
                if (found == circleOf.end() || !staysIn(mention))
                    continue;
                auto& types = _result.circles[found->second].types;
                auto const* const by = _types[mention.by].declaration;
                if (types.empty() || types.back().type != by)
                    types.push_back({ .type = by, .through = std::string { mention.part } });
            }
        }

        /// The mark of places that are inside for certain; the others have the index of an unknown type.
        static constexpr auto Certain = NoGroup - 1;

        ResolvedFile const& _file;
        ModuleExports const& _imported;
        CircleThrough _through;
        TypeCircles _result;
        std::string_view _part; ///< The field or case that is being read.
        std::vector<Type> _types;
        std::map<TypeRef, uint32_t> _numbers; ///< The types by their names.
        std::vector<Mention> _mentions;
        std::vector<Unknown> _unknown;
        Edges _places = Edges(2); ///< For each place those that are inside if it is.
    };
} // namespace

TypeCircles findTypeCircles(RuleInput const& input, CircleThrough through)
{
    return CircleFinder { input, through }.find();
}

} // namespace endo::frontend
