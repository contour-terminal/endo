// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/check/TypeOutput.hpp>

namespace endo::frontend
{

namespace
{
    using typedtree::TypeId;
    using typedtree::TypeTable;

    /// Makes a type of the typed tree.
    [[nodiscard]] typedtree::Type typeOfKind(TermKind kind, std::vector<TypeId> parts)
    {
        switch (kind)
        {
            case TermKind::Function:
                return typedtree::FunctionType { .parameter = parts[0], .result = parts[1] };
            case TermKind::List: return typedtree::ListType { parts[0] };
            case TermKind::Option: return typedtree::OptionType { parts[0] };
            case TermKind::Result: return typedtree::ResultType { .ok = parts[0], .error = parts[1] };
            case TermKind::Ref: return typedtree::RefType { parts[0] };
            case TermKind::Lazy: return typedtree::LazyType { parts[0] };
            case TermKind::Seq: return typedtree::SeqType { parts[0] };
            default: return typedtree::TupleType { std::move(parts) };
        }
    }

    /// Converts the types of one definition at the top level.
    class TypeConverter
    {
      public:
        /// @param unifier Has the types.
        /// @param types Receives them.
        TypeConverter(Unifier& unifier, TypeTable& types): _unifier { unifier }, _types { types } {}

        /// Gives the variables of something generic their numbers, unless they have one.
        /// @return The numbers.
        std::vector<uint32_t> addVariables(std::span<TermId const> variables)
        {
            return variables | std::views::transform([&](TermId variable) {
                       return _numbers.try_emplace(variable, static_cast<uint32_t>(_numbers.size()))
                           .first->second;
                   })
                   | std::ranges::to<std::vector>();
        }

        /// @return The type; none if a part of it is not known, or has an error.
        [[nodiscard]] std::optional<TypeId> convert(TermId type)
        {
            type = _unifier.resolve(type);
            if (auto const known = _known.find(type); known != _known.end())
                return known->second;
            for (auto const part: _unifier.partsFirst(type))
                if (!_known.contains(part))
                    _known.emplace(part, convertPart(part));
            return _known.at(type);
        }

        /// @return Whether a type is a variable without a number.
        [[nodiscard]] bool isUnknown(TermId type) const
        {
            auto const kind = _unifier.kind(type);
            return (kind == TermKind::Variable || kind == TermKind::Rigid) && !_numbers.contains(type);
        }

      private:
        [[nodiscard]] std::optional<TypeId> convertPart(TermId type)
        {
            auto const kind = _unifier.kind(type);
            if (kind == TermKind::Any || isUnknown(type))
                return std::nullopt;
            if (kind == TermKind::Variable || kind == TermKind::Rigid)
                return _types.intern(typedtree::TypeVariable { _numbers.at(type) });
            if (kind == TermKind::Primitive)
                return _types.intern(typedtree::PrimitiveType { _unifier.primitiveOf(type) });
            auto parts = std::vector<TypeId> {};
            for (auto const part: _unifier.parts(type))
            {
                auto const known = _known.at(_unifier.resolve(part));
                if (!known)
                    return std::nullopt;
                parts.push_back(*known);
            }
            if (kind != TermKind::Named)
                return _types.intern(typeOfKind(kind, std::move(parts)));
            auto const& name = _unifier.nameOf(type);
            return _types.intern(typedtree::NamedType {
                .module = name.module, .name = name.name, .arguments = std::move(parts) });
        }

        Unifier& _unifier;
        TypeTable& _types;
        std::unordered_map<TermId, uint32_t> _numbers;
        std::unordered_map<TermId, std::optional<TypeId>> _known;
    };

    /// @return The limits, without those that another one implies.
    [[nodiscard]] std::vector<TypeLimit> limitsFrom(LimitSet limits)
    {
        // Each one implies those behind it.
        constexpr auto Strongest =
            std::to_array<TypeLimit>({ TypeLimit::Ordered, TypeLimit::Comparable, TypeLimit::FunctionFree });
        for (auto const limit: Strongest)
            if (limits.contains(limit))
                return { limit };
        return {};
    }

    /// Goes over a file and converts the types of its parts.
    class TypeOutput
    {
      public:
        TypeOutput(TypedFile& file, InferredTypes const& types, Unifier& unifier, TypeErrors& errors):
            _file { file },
            _inferred { types },
            _unifier { unifier },
            _errors { errors },
            _main { unifier, file.types }
        {
        }

        void run()
        {
            visitAll(_file.resolved.file.statements);
            reportUnknown();
            for (auto const& binding: _file.resolved.bindings)
                if (binding.visibility != syntax::Visibility::Private)
                    addExport(binding);
        }

      private:
        /// Where a type that is not known shows best.
        struct Unknown
        {
            SourceRange range; ///< The place.
            TermId type {};    ///< The type there.
            uint32_t parts {}; ///< The size of that type.
        };

        void visitAll(std::span<syntax::StmtPtr const> statements)
        {
            for (auto const& statement: statements)
            {
                if (auto const* const module = std::get_if<syntax::ModuleDecl>(&statement->node))
                {
                    if (auto const* const block = std::get_if<syntax::Block>(&module->body->node))
                        visitAll(block->statements);
                }
                else if (auto const* const let = std::get_if<syntax::Let>(&statement->node))
                {
                    std::ranges::for_each(let->bindings, [&](auto const& each) { visitBinding(each); });
                }
                else
                {
                    _hasTooLarge = false;
                    visit(*statement, _main);
                }
            }
        }

        /// A definition with parameters or type variables counts its variables on its own.
        void visitBinding(syntax::Binding const& binding)
        {
            _hasTooLarge = false;
            auto own = TypeConverter { _unifier, _file.types };
            auto const* const scheme = schemeAt(binding.target->id);
            auto const hasOwn =
                !binding.parameters.empty() || (scheme != nullptr && !scheme->variables.empty());
            visitChildren(binding, hasOwn ? own : _main);
        }

        [[nodiscard]] InferredScheme const* schemeAt(syntax::NodeId node) const
        {
            auto const scheme = _inferred.definitions.find(node);
            return scheme == _inferred.definitions.end() ? nullptr : &scheme->second;
        }

        template <typename Part>
        void visitChildren(Part const& part, TypeConverter& converter)
        {
            syntax::forEachChild(part, [&](auto const& child) { visit(child, converter); });
        }

        template <typename Node>
        void visit(Node const& node, TypeConverter& converter)
        {
            if constexpr (std::is_same_v<Node, syntax::Stmt>)
                // The definitions of a group can use the variables of each other.
                if (auto const* const let = std::get_if<syntax::Let>(&node.node))
                    for (auto const& binding: let->bindings)
                        if (auto const* const scheme = schemeAt(binding.target->id))
                            converter.addVariables(scheme->variables);
            if constexpr (std::is_same_v<Node, syntax::Pattern>)
                if (auto const* const scheme = schemeAt(node.id);
                    scheme != nullptr && !scheme->variables.empty())
                    addGenerics(node.id, *scheme, converter);
            if constexpr (std::is_same_v<Node, syntax::Pattern> || std::is_same_v<Node, syntax::Expr>)
                addType(node.id, node.range, converter);
            visitChildren(node, converter);
        }

        void addGenerics(syntax::NodeId node, InferredScheme const& scheme, TypeConverter& converter)
        {
            auto generics = Generics { .variables = converter.addVariables(scheme.variables), .limits = {} };
            for (auto const variable: scheme.variables)
                generics.limits.push_back(limitsFrom(_unifier.state(variable).limits));
            _file.generics.emplace(node, std::move(generics));
        }

        void addType(syntax::NodeId node, SourceRange range, TypeConverter& converter)
        {
            auto const inferred = _inferred.typeOf[std::to_underlying(node)];
            if (!inferred)
                return;
            auto const known = converter.convert(*inferred);
            if (!known)
                noteUnknown(range, *inferred, converter);
            else if (!_unifier.isTooLarge(*inferred))
                _file.typeOf.emplace(node, *known);
            else if (!std::exchange(_hasTooLarge, true))
                _errors.tooLarge(range);

            if (auto const member = _inferred.members.find(node); member != _inferred.members.end())
                _file.members.emplace(node, member->second);
            auto const arguments = _inferred.typeArguments.find(node);
            if (arguments == _inferred.typeArguments.end())
                return;
            auto converted = std::vector<TypeId> {};
            for (auto const argument: arguments->second)
                if (auto const type = converter.convert(argument))
                    converted.push_back(*type);
            if (converted.size() == arguments->second.size())
                _file.typeArguments.emplace(node, std::move(converted));
        }

        void noteUnknown(SourceRange range, TermId type, TypeConverter const& converter)
        {
            auto const parts = _unifier.partsFirst(type);
            for (auto const part: parts)
            {
                if (!converter.isUnknown(part) || _inferred.reported.contains(part))
                    continue;
                auto const size = static_cast<uint32_t>(parts.size());
                auto const [entry, isNew] =
                    _unknown.try_emplace(part, Unknown { .range = range, .type = type, .parts = size });
                if (!isNew && size < entry->second.parts)
                    entry->second = { .range = range, .type = type, .parts = size };
            }
        }

        void reportUnknown()
        {
            auto places = std::vector<Unknown> {};
            for (auto const& [variable, place]: _unknown)
                places.push_back(place);
            auto const position = [](Unknown const& place) {
                return std::pair { place.range.line, place.range.column };
            };
            std::ranges::sort(places, {}, position);
            auto const others = std::ranges::unique(places, {}, position);
            places.erase(others.begin(), others.end());
            for (auto const& place: places)
            {
                auto write = TermWriter { _unifier };
                _errors.report(
                    place.range,
                    std::format("the type of this is not known, only that it is {}", write(place.type)),
                    "add a type annotation, as in (x: list<i64>)");
            }
        }

        void addExport(ResolvedBinding const& binding)
        {
            // A later definition with the same name hides this one.
            _file.exports.erase(binding.name);
            auto const* const scheme = schemeAt(binding.node);
            if (scheme == nullptr || _unifier.isTooLarge(scheme->type))
                return;
            auto result = Scheme {};
            auto converter = TypeConverter { _unifier, result.types };
            converter.addVariables(scheme->variables);
            auto const type = converter.convert(scheme->type);
            if (!type)
                return;
            result.type = *type;
            for (auto const variable: scheme->variables)
                result.variables.push_back(limitsFrom(_unifier.state(variable).limits));
            _file.exports.emplace(binding.name, std::move(result));
        }

        TypedFile& _file;
        InferredTypes const& _inferred;
        Unifier& _unifier;
        TypeErrors& _errors;
        TypeConverter _main; ///< For what is not in a definition with variables of its own.
        std::unordered_map<TermId, Unknown> _unknown;
        bool _hasTooLarge =
            false; ///< Whether that has been reported for the current statement or definition.
    };
} // namespace

void writeTypes(TypedFile& file, InferredTypes const& types, Unifier& unifier, TypeErrors& errors)
{
    TypeOutput { file, types, unifier, errors }.run();
}

} // namespace endo::frontend
