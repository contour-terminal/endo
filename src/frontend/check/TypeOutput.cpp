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

#include <frontend/check/TypeAliases.hpp>
#include <frontend/check/TypeOutput.hpp>

namespace endo::frontend
{

namespace
{
    using typedtree::TypeId;
    using typedtree::TypeTable;

    /// Makes a type of the typed tree.
    /// @param passing For a function, what it does with its argument.
    [[nodiscard]] typedtree::Type typeOfKind(TermKind kind,
                                             std::vector<TypeId> parts,
                                             typedtree::Passing passing)
    {
        switch (kind)
        {
            case TermKind::Function:
                return typedtree::FunctionType { .parameter = parts[0],
                                                 .result = parts[1],
                                                 .passing = passing };
            case TermKind::List: return typedtree::ListType { parts[0] };
            case TermKind::Option: return typedtree::OptionType { parts[0] };
            case TermKind::Result: return typedtree::ResultType { .ok = parts[0], .error = parts[1] };
            case TermKind::Ref: return typedtree::RefType { parts[0] };
            case TermKind::Lazy: return typedtree::LazyType { parts[0] };
            case TermKind::Seq: return typedtree::SeqType { parts[0] };
            default: return typedtree::TupleType { std::move(parts) };
        }
    }

    /// Whether a type says what a function does with its arguments.
    enum class Modes : uint8_t
    {
        ForTree, ///< Only `mut`, since such an argument has another type in the tree, see inTree().
        Written, ///< Yes.
    };

    /// Converts the types of one definition at the top level, or of a generic one inside of it.
    class TypeConverter
    {
      public:
        /// @param unifier Has the types.
        /// @param types Receives them.
        /// @param modes Whether the types have the modes of parameters.
        TypeConverter(Unifier& unifier, TypeTable& types, Modes modes):
            _unifier { unifier }, _types { types }, _modes { modes }
        {
        }

        /// @param outer Converts the types around the definition; must outlive this object. Its variables are
        ///        known in here too, and those of this one get the numbers behind them.
        explicit TypeConverter(TypeConverter& outer):
            _unifier { outer._unifier }, _types { outer._types }, _modes { outer._modes }, _outer { &outer }
        {
        }

        TypeConverter(TypeConverter const&) = delete;
        TypeConverter(TypeConverter&&) = delete;
        TypeConverter& operator=(TypeConverter const&) = delete;
        TypeConverter& operator=(TypeConverter&&) = delete;
        ~TypeConverter() = default;

        /// Gives the variables of something generic their numbers, unless they have one.
        /// @return The numbers.
        std::vector<uint32_t> addVariables(std::span<TermId const> variables)
        {
            auto numbers = std::vector<uint32_t> {};
            for (auto const variable: variables)
            {
                auto const known = numberOf(variable);
                numbers.push_back(known ? *known : _numbers.emplace(variable, nextNumber()).first->second);
            }
            return numbers;
        }

        /// @return The type; none if a part of it is not known, or has an error.
        [[nodiscard]] std::optional<TypeId> convert(TermId type)
        {
            type = _unifier.resolve(type);
            if (auto const* const known = find(type))
                return *known;
            for (auto const part: _unifier.partsFirst(type))
                if (find(part) == nullptr)
                    _known.emplace(part, convertPart(part));
            return *find(type);
        }

        /// @return Whether a type is a variable without a number.
        [[nodiscard]] bool isUnknown(TermId type) const
        {
            auto const kind = _unifier.kind(type);
            return (kind == TermKind::Variable || kind == TermKind::Rigid) && !numberOf(type);
        }

      private:
        [[nodiscard]] uint32_t nextNumber() { return _outer == nullptr ? _count++ : _outer->nextNumber(); }

        /// @return The number of a variable that is known here.
        [[nodiscard]] std::optional<uint32_t> numberOf(TermId variable) const
        {
            for (auto const* converter = this; converter != nullptr; converter = converter->_outer)
                if (auto const number = converter->_numbers.find(variable);
                    number != converter->_numbers.end())
                    return number->second;
            return std::nullopt;
        }

        /// @return What a type was converted to; null if it has not been looked at.
        [[nodiscard]] std::optional<TypeId> const* find(TermId type) const
        {
            if (auto const known = _known.find(type); known != _known.end())
                return &known->second;
            // What is not known outside can have a variable of this definition.
            for (auto const* converter = _outer; converter != nullptr; converter = converter->_outer)
                if (auto const known = converter->_known.find(type);
                    known != converter->_known.end() && known->second)
                    return &known->second;
            return nullptr;
        }

        [[nodiscard]] std::optional<TypeId> convertPart(TermId type)
        {
            auto const kind = _unifier.kind(type);
            if (kind == TermKind::Any || isUnknown(type))
                return std::nullopt;
            if (kind == TermKind::Variable || kind == TermKind::Rigid)
                return _types.intern(typedtree::TypeVariable { *numberOf(type) });
            if (kind == TermKind::Primitive)
                return _types.intern(typedtree::PrimitiveType { _unifier.primitiveOf(type) });
            auto parts = std::vector<TypeId> {};
            for (auto const part: _unifier.parts(type))
            {
                auto const& known = *find(_unifier.resolve(part));
                if (!known)
                    return std::nullopt;
                parts.push_back(*known);
            }
            if (kind != TermKind::Named)
            {
                auto passing =
                    kind == TermKind::Function ? _unifier.passingOf(type) : typedtree::Passing::Look;
                if (_modes == Modes::ForTree && passing == typedtree::Passing::Take)
                    passing = typedtree::Passing::Look;
                // What the tree needs has to stand in front of it.
                if (_modes == Modes::ForTree && passing == typedtree::Passing::Change)
                    std::ignore = _types.intern(typedtree::RefType { parts[0] });
                return _types.intern(typeOfKind(kind, std::move(parts), passing));
            }
            auto const& name = _unifier.nameOf(type);
            return _types.intern(typedtree::NamedType {
                .module = name.module, .name = name.name, .arguments = std::move(parts) });
        }

        Unifier& _unifier;
        TypeTable& _types;
        Modes _modes;
        TypeConverter* _outer = nullptr; ///< Converts the types around this definition.
        uint32_t _count = 0;             ///< The number of variables, if there is nothing around it.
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

    /// @return A type in its final form, with a table of its own; nothing if a part of it is not known.
    [[nodiscard]] std::optional<Scheme> schemeFrom(Unifier& unifier, InferredScheme const& scheme)
    {
        auto result = Scheme {};
        auto converter = TypeConverter { unifier, result.types, Modes::Written };
        converter.addVariables(scheme.variables);
        auto const type = converter.convert(scheme.type);
        if (!type)
            return std::nullopt;
        result.type = *type;
        for (auto const variable: scheme.variables)
            result.variables.push_back(limitsFrom(unifier.state(variable).limits));
        return result;
    }

    /// Converts what the types are made of that a file declares.
    class DeclarationOutput
    {
      public:
        DeclarationOutput(DeclaredTypes const& declared, Unifier& unifier):
            _declared { declared }, _unifier { unifier }
        {
        }

        [[nodiscard]] std::map<std::string, TypeParts, std::less<>> run()
        {
            auto types = std::map<std::string, TypeParts, std::less<>> {};
            auto const addAll = [&](auto const& declared) {
                for (auto const& [name, type]: declared)
                    if (name.module.empty())
                        types.emplace(
                            name.name,
                            TypeParts { .valueTypes = valueTypesOf(name), .definition = partsOf(type) });
            };
            addAll(_declared.records());
            addAll(_declared.unions());
            addAll(_declared.aliases());
            return types;
        }

      private:
        [[nodiscard]] std::vector<std::optional<Scheme>> valueTypesOf(TypeName const& name)
        {
            return *_declared.parametersOf(name)
                   | std::views::transform([&](std::optional<TermId> const& parameter) {
                         return parameter.and_then([&](TermId type) {
                             return schemeFrom(_unifier, { .type = type, .variables = {} });
                         });
                     })
                   | std::ranges::to<std::vector>();
        }

        [[nodiscard]] std::vector<TypePart> partsOf(std::vector<DeclaredField> const& fields)
        {
            return fields | std::views::transform([&](DeclaredField const& field) {
                       return TypePart { .name = field.name, .type = schemeFrom(_unifier, field.type) };
                   })
                   | std::ranges::to<std::vector>();
        }

        [[nodiscard]] std::vector<TypePart> partsOf(DeclaredRecord const& type)
        {
            return partsOf(type.fields);
        }

        [[nodiscard]] std::vector<CaseParts> partsOf(DeclaredUnion const& type)
        {
            return type.cases | std::views::transform([&](DeclaredCase const& each) {
                       return CaseParts { .name = each.name,
                                          .parts = partsOf(each.parts),
                                          .make = schemeFrom(_unifier, each.make) };
                   })
                   | std::ranges::to<std::vector>();
        }

        [[nodiscard]] ConversionParts partsOf(DeclaredAlias const& type)
        {
            return { .base = schemeFrom(_unifier, type.base),
                     .make = schemeFrom(_unifier, type.make),
                     .tryToMake = schemeFrom(_unifier, type.tryToMake) };
        }

        DeclaredTypes const& _declared;
        Unifier& _unifier;
    };

    /// Goes over a file and converts the types of its parts.
    class TypeOutput
    {
      public:
        TypeOutput(TypedFile& file,
                   InferredTypes const& types,
                   DeclaredTypes const& declared,
                   Unifier& unifier,
                   TypeErrors& errors):
            _file { file },
            _inferred { types },
            _unifier { unifier },
            _aliases { declared, unifier },
            _errors { errors },
            _main { unifier, file.types, Modes::ForTree }
        {
        }

        void run()
        {
            visitAll(_file.resolved.file.statements);
            reportUnknown();
            for (auto const& [binding, name]:
                 std::views::zip(_file.resolved.bindings, interfaceNamesOf(_file.resolved)))
                if (name && binding.visibility != syntax::Visibility::Private)
                    addExport(binding, *name);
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
            auto own = TypeConverter { _unifier, _file.types, Modes::ForTree };
            auto const* const scheme = schemeAt(binding.target->id);
            auto const hasOwn =
                !binding.parameters.empty() || (scheme != nullptr && !scheme->variables.empty());
            visitChildren(binding, hasOwn ? own : _main);
        }

        /// The variables of a generic definition are not known outside of it, not even in its group.
        void visitLocal(syntax::Binding const& binding, TypeConverter& around)
        {
            auto const* const scheme = schemeAt(binding.target->id);
            if (scheme == nullptr || scheme->variables.empty())
            {
                visitChildren(binding, around);
                return;
            }
            auto own = TypeConverter { around };
            visitChildren(binding, own);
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
                if (auto const* const let = std::get_if<syntax::Let>(&node.node))
                {
                    for (auto const& binding: let->bindings)
                        visitLocal(binding, converter);
                    return;
                }
            if constexpr (std::is_same_v<Node, syntax::Pattern>)
                if (auto const* const scheme = schemeAt(node.id);
                    scheme != nullptr && !scheme->variables.empty())
                    addGenerics(node.id, *scheme, converter);
            if constexpr (std::is_same_v<Node, syntax::Pattern> || std::is_same_v<Node, syntax::Expr>)
                addType(node.id, node.range, converter);
            // The condition of a type that depends on values is a function with these.
            if constexpr (std::is_same_v<Node, syntax::TypeExpr>)
                addTypeArguments(node.id, converter);
            visitChildren(node, converter);
        }

        void addGenerics(syntax::NodeId node, InferredScheme const& scheme, TypeConverter& converter)
        {
            auto generics = Generics { .variables = converter.addVariables(scheme.variables), .limits = {} };
            for (auto const variable: scheme.variables)
                generics.limits.push_back(limitsFrom(_unifier.state(variable).limits));
            _file.generics.emplace(node, std::move(generics));
        }

        /// @return What a function does with each argument, up to the last one that it does not only look at.
        [[nodiscard]] std::vector<typedtree::Passing> modesOf(TermId type) const
        {
            auto modes = std::vector<typedtree::Passing> {};
            auto count = std::size_t { 0 };
            // A function type can have a name.
            for (type = _aliases.plain(type); _unifier.kind(type) == TermKind::Function;
                 type = _aliases.plain(_unifier.part(type, 1)))
            {
                modes.push_back(_unifier.passingOf(type));
                if (modes.back() != typedtree::Passing::Look)
                    count = modes.size();
            }
            modes.resize(count);
            return modes;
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

            if (auto modes = modesOf(*inferred); !modes.empty())
                _file.passing.emplace(node, std::move(modes));
            if (auto const member = _inferred.members.find(node); member != _inferred.members.end())
                _file.members.emplace(node, member->second);
            addTypeArguments(node, converter);
        }

        void addTypeArguments(syntax::NodeId node, TypeConverter& converter)
        {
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
            // A part of it is not known because of an error that has been reported, and maybe this one too.
            auto const followsFromError =
                std::ranges::any_of(parts, [&](TermId part) { return _unifier.kind(part) == TermKind::Any; });
            auto const place =
                Unknown { .range = range, .type = type, .parts = static_cast<uint32_t>(parts.size()) };
            auto first = std::optional<TermId> {};
            for (auto const part: parts)
            {
                if (!converter.isUnknown(part) || _inferred.reported.contains(part))
                    continue;
                if (!followsFromError)
                {
                    auto const [entry, isNew] = _unknown.try_emplace(part, place);
                    if (!isNew && place.parts < entry->second.parts)
                        entry->second = place;
                }
                if (first)
                    _sameMistake.insert_or_assign(mistakeOf(part), mistakeOf(*first));
                else
                    first = part;
            }
        }

        /// @return One of the variables that are reported together, always the same one: those that occur in
        ///         one type. An annotation at one place mostly makes all of them known.
        [[nodiscard]] TermId mistakeOf(TermId variable)
        {
            auto next = _sameMistake.try_emplace(variable, variable).first;
            while (next->second != next->first)
            {
                auto const further = _sameMistake.find(next->second);
                next->second = further->second;
                next = further;
            }
            return next->first;
        }

        void reportUnknown()
        {
            auto const position = [](Unknown const& place) {
                return std::pair { place.range.line, place.range.column };
            };
            auto smallest = std::unordered_map<TermId, Unknown> {};
            for (auto const& [variable, place]: _unknown)
            {
                auto const [entry, isNew] = smallest.try_emplace(mistakeOf(variable), place);
                auto const order = [&](Unknown const& each) {
                    return std::pair { each.parts, position(each) };
                };
                if (!isNew && order(place) < order(entry->second))
                    entry->second = place;
            }
            auto places = std::views::values(smallest) | std::ranges::to<std::vector>();
            std::ranges::sort(places, {}, position);
            auto const others = std::ranges::unique(places, {}, position);
            places.erase(others.begin(), others.end());
            for (auto const& place: places)
            {
                auto write = TermWriter { _unifier };
                _errors.report(place.range,
                               std::format("{}, only that it is {}", UnknownTypeMessage, write(place.type)),
                               "add a type annotation, as in (x: list<i64>)");
            }
        }

        void addExport(ResolvedBinding const& binding, std::string const& name)
        {
            // A later definition with the same name hides this one.
            _file.exports.erase(name);
            auto const* const scheme = schemeAt(binding.node);
            if (scheme == nullptr || _unifier.isTooLarge(scheme->type))
                return;
            if (auto result = schemeFrom(_unifier, *scheme))
                _file.exports.emplace(name, *std::move(result));
        }

        TypedFile& _file;
        InferredTypes const& _inferred;
        Unifier& _unifier;
        TypeAliases _aliases;
        TypeErrors& _errors;
        TypeConverter _main; ///< For what is not in a definition with variables of its own.
        std::unordered_map<TermId, Unknown> _unknown;
        std::unordered_map<TermId, TermId> _sameMistake; ///< See mistakeOf().
        bool _hasTooLarge =
            false; ///< Whether that has been reported for the current statement or definition.
    };
} // namespace

void writeTypes(TypedFile& file,
                InferredTypes const& types,
                DeclaredTypes const& declared,
                Unifier& unifier,
                TypeErrors& errors)
{
    TypeOutput { file, types, declared, unifier, errors }.run();
    file.declared = DeclarationOutput { declared, unifier }.run();
}

} // namespace endo::frontend
