// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstdint>
#include <format>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/check/BuiltinSchemes.hpp>
#include <frontend/check/DeclaredTypes.hpp>
#include <frontend/check/FileNames.hpp>
#include <frontend/check/HeldTypes.hpp>
#include <frontend/check/Inference.hpp>
#include <frontend/check/Inferrer.hpp>
#include <frontend/check/OpenFacts.hpp>
#include <frontend/check/Ownership.hpp>
#include <frontend/check/SessionPart.hpp>
#include <frontend/check/TypeErrors.hpp>
#include <frontend/check/TypeOutput.hpp>
#include <frontend/check/Unifier.hpp>
#include <frontend/syntax/LostNames.hpp>

namespace endo::frontend
{

namespace
{
    /// `None` or `[]` alone at the prompt is only shown, so it does not matter which type its missing part
    /// has. A function is no value that can be shown, and says that it needs an argument.
    /// @param file The part that was typed.
    void closeBareValue(syntax::File const& file,
                        InferredTypes const& types,
                        Unifier& unifier,
                        TypeErrors& errors)
    {
        auto const* const line = file.statements.size() == 1
                                     ? std::get_if<syntax::ExprStmt>(&file.statements.front()->node)
                                     : nullptr;
        auto const type = line == nullptr ? std::nullopt : types.typeOf[std::to_underlying(line->expr->id)];
        if (!type)
            return;
        auto const isOpen = [&](TermId part) {
            return unifier.kind(part) == TermKind::Variable;
        };
        auto const parts = unifier.partsFirst(*type);
        if (unifier.kind(unifier.resolve(*type)) == TermKind::Function && std::ranges::any_of(parts, isOpen))
        {
            auto write = TermWriter { unifier };
            errors.report(line->expr->range, missingArgumentMessage(*line->expr, write(*type)));
            unifier.giveUp(*type);
            return;
        }
        for (auto const part: parts)
            if (isOpen(part))
                // If that does not fit, the type stays unknown, which is reported.
                std::ignore = unifier.unify(part, unifier.primitive(typedtree::Primitive::Unit));
    }
} // namespace

namespace
{
    /// @return The name of a function, as a program writes it.
    [[nodiscard]] std::string nameIn(Target const& function, ResolvedFile const& file)
    {
        if (auto const* const own = std::get_if<TopLevelRef>(&function))
            return file.bindings.at(std::to_underlying(own->binding)).name;
        if (auto const* const import = std::get_if<ImportRef>(&function))
            return std::format("{}.{}", import->module, import->name);
        auto const* const builtin = std::get_if<BuiltinRef>(&function);
        return builtin == nullptr ? std::string {} : builtin->name;
    }

    /// Adds the types with `closed by`.
    void addKinds(ResolvedFile const& file,
                  std::span<syntax::StmtPtr const> statements,
                  std::string const& prefix,
                  OwnedKinds& kinds)
    {
        for (auto const& statement: statements)
            if (auto const* const module = std::get_if<syntax::ModuleDecl>(&statement->node))
                addKinds(file, statementsOf(*module), std::format("{}{}.", prefix, module->name.name), kinds);
            else if (auto const* const type = std::get_if<syntax::TypeDecl>(&statement->node);
                     type != nullptr && type->closing)
                if (auto const target = file.targets.find(type->closing->id); target != file.targets.end())
                    kinds.add({},
                              prefix + type->name.name,
                              { .finishedBy = nameIn(target->second, file),
                                .function = target->second,
                                .verb = "close",
                                .participle = "closed" });
    }

    /// @return All kinds of values that somebody has to finish.
    [[nodiscard]] OwnedKinds ownedKindsOf(ResolvedFile const& file,
                                          Catalogue const& catalogue,
                                          ModuleExports const& imported)
    {
        auto kinds = catalogue.ownedKinds();
        for (auto const* const module: reachableModules(imported))
            for (auto const& [name, type]: module->types)
                if (type.kind)
                    kinds.add(module->name, name, *type.kind);
        addKinds(file, file.file.statements, {}, kinds);
        return kinds;
    }
} // namespace

TypedFile infer(ResolvedFile file,
                Catalogue const& catalogue,
                ModuleExports const& imported,
                Diagnostics& diagnostics,
                std::set<TypeName> const* shown)
{
    auto result = TypedFile { .resolved = std::move(file) };
    auto declared = DeclaredTypes { shown };
    auto unifier = Unifier { [&](TypeName const& type, TypeLimit limit) {
                                return type.module == BuiltinModule ? builtinTypeMeets(catalogue, type, limit)
                                                                    : declared.meets(type, limit);
                            },
                             [&](TypeName const& type) { return declared.textOf(type); } };
    auto errors = TypeErrors { unifier, result.resolved.misread };
    auto types = Inferrer { result.resolved, catalogue, imported, declared, unifier, errors }.run();
    if (shown != nullptr && result.resolved.file.name.empty())
        closeBareValue(result.resolved.file, types, unifier, errors);
    writeTypes(result, types, declared, unifier, errors);
    result.ownedKinds = ownedKindsOf(result.resolved, catalogue, imported);
    result.commands = std::move(types.commands);
    result.conditions = std::move(types.conditions);
    std::move(errors).moveTo(diagnostics);
    return result;
}

namespace
{
    /// Gives the types that a file declares the name of its module, wherever a type has one of them as a
    /// part.
    class ModuleNamer
    {
      public:
        /// @param module The name; must outlive this object.
        explicit ModuleNamer(std::string const& module): _module { module } {}

        [[nodiscard]] Scheme operator()(Scheme const& scheme) const
        {
            auto named = Scheme { .types = {}, .type = scheme.type, .variables = scheme.variables };
            // A new name keeps different types different, so each one gets the same id again.
            for (auto const id: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(scheme.types.size())))
            {
                auto type = scheme.types[typedtree::TypeId { id }];
                if (auto* const own = std::get_if<typedtree::NamedType>(&type);
                    own != nullptr && own->module.empty())
                    own->module = _module;
                std::ignore = named.types.intern(std::move(type));
            }
            return named;
        }

        [[nodiscard]] std::optional<Scheme> operator()(std::optional<Scheme> const& scheme) const
        {
            return scheme.transform(*this);
        }

        [[nodiscard]] TypePart operator()(TypePart const& part) const
        {
            return { .name = part.name, .type = (*this)(part.type), .effects = part.effects };
        }

        [[nodiscard]] CaseParts operator()(CaseParts const& each) const
        {
            return { .name = each.name, .parts = (*this)(each.parts), .make = (*this)(each.make) };
        }

        [[nodiscard]] ConversionParts operator()(ConversionParts const& parts) const
        {
            return { .base = (*this)(parts.base),
                     .make = (*this)(parts.make),
                     .tryToMake = (*this)(parts.tryToMake),
                     .effects = parts.effects };
        }

        [[nodiscard]] TypeParts operator()(TypeParts const& type) const
        {
            return { .valueTypes = (*this)(type.valueTypes),
                     .definition = std::visit(
                         [&](auto const& parts) { return decltype(type.definition) { (*this)(parts) }; },
                         type.definition) };
        }

        template <typename Part>
        [[nodiscard]] std::vector<Part> operator()(std::vector<Part> const& parts) const
        {
            return parts | std::views::transform([&](Part const& part) { return (*this)(part); })
                   | std::ranges::to<std::vector>();
        }

      private:
        std::string const& _module;
    };

    /// Fills in the effects that other files count, from what stands in the file.
    class EffectFiller
    {
      public:
        /// @param interface Has the types already; must outlive this object.
        /// @param file The file; must outlive this object.
        EffectFiller(ModuleInterface& interface, TypedFile const& file):
            _interface { interface }, _file { file }
        {
            for (auto const& [binding, name]:
                 std::views::zip(file.resolved.bindings, interfaceNamesOf(file.resolved)))
                if (name)
                    _places.emplace(binding.node,
                                    Place { .binding = &binding, .value = &interface.values.at(*name) });
        }

        /// The effects in declared types, and those of using a name. They stand in the source.
        void fillWritten(std::span<syntax::StmtPtr const> statements, std::string const& prefix = {}) const
        {
            for (auto const& statement: statements)
            {
                if (auto const* const type = std::get_if<syntax::TypeDecl>(&statement->node))
                {
                    fill(*type, prefix);
                }
                else if (auto const* const property = std::get_if<syntax::PropertyDecl>(&statement->node))
                {
                    if (_file.effects)
                        fill(*property);
                }
                else if (auto const* const let = std::get_if<syntax::Let>(&statement->node))
                {
                    fill(*let);
                }
                else if (auto const* const module = std::get_if<syntax::ModuleDecl>(&statement->node))
                {
                    if (auto const* const block = std::get_if<syntax::Block>(&module->body->node))
                        fillWritten(block->statements, prefix + module->name.name + ".");
                }
            }
        }

        /// The effects of functions and values, which the inference has found or read from their heads.
        void fillFound() const
        {
            if (!_file.effects)
                return;
            for (auto const& binding: _file.resolved.bindings)
                if (auto* const value = isHalf(binding) ? nullptr : valueAt(binding.node))
                    if (auto const known = _file.effects->definitions.find(binding.node);
                        known != _file.effects->definitions.end())
                        value->effects = ValueEffects { .type = known->second, .get = {}, .set = {} };
        }

        /// What the types and effects do not say.
        void fillOpen(OpenFactsOfFile const& facts) const
        {
            auto filled = std::unordered_map<ModuleValue const*, OpenFacts> {};
            for (auto const& binding: _file.resolved.bindings)
            {
                auto* const value = valueAt(binding.node);
                if (value == nullptr)
                    continue;
                // The halves of two properties of a session can share a name, so the worse answer counts.
                auto const [known, isNew] = filled.try_emplace(value, facts.definitions.at(binding.node));
                if (!isNew)
                    known->second = worseOf(known->second, facts.definitions.at(binding.node));
                value->conditions = known->second.conditions;
                value->waitsForProof = known->second.waitsForProof;
                value->undeclared = known->second.undeclared;
                value->furtherEffects = known->second.furtherEffects;
            }
        }

      private:
        /// A definition, and what others know of it.
        struct Place
        {
            ResolvedBinding const* binding;
            ModuleValue* value;
        };

        /// @param node See ResolvedBinding::node. In a session, several definitions can have one name.
        /// @return What others know of the definition; null if they cannot use it.
        [[nodiscard]] ModuleValue* valueAt(syntax::NodeId node) const
        {
            auto const place = _places.find(node);
            return place == _places.end() ? nullptr : place->second.value;
        }

        /// @return Whether it is the `get` or `set` of a property.
        [[nodiscard]] static bool isHalf(ResolvedBinding const& binding)
        {
            return binding.kind == BindingKind::Getter || binding.kind == BindingKind::Setter;
        }

        [[nodiscard]] static OpenFacts worseOf(OpenFacts const& left, OpenFacts const& right)
        {
            // What is certain says more than what is not known.
            auto const worse = [](Answer first, Answer second) {
                return first == Answer::Yes || second == Answer::No ? first : second;
            };
            return { .conditions = worse(left.conditions, right.conditions),
                     .isOfOthers = worse(left.isOfOthers, right.isOfOthers),
                     .waitsForProof = worse(left.waitsForProof, right.waitsForProof),
                     .undeclared = left.undeclared | right.undeclared,
                     .furtherEffects = worse(left.furtherEffects, right.furtherEffects) };
        }

        /// Another file sees each change of a `let mut`. Reading any other name does nothing.
        void fill(syntax::Let const& let) const
        {
            auto const reading = let.kind == syntax::LetKind::Mutable
                                     ? typedtree::EffectSet { typedtree::Effect::State }
                                     : typedtree::EffectSet {};
            for (auto const& binding: let.bindings)
                syntax::forEachName(*binding.target, [&](syntax::Pattern const& each) {
                    if (auto* const value = valueAt(each.id); value != nullptr && value->effects)
                        value->effects->get = LatentEffects { .own = reading, .ofParameters = {} };
                });
        }

        void fill(syntax::PropertyDecl const& property) const
        {
            auto isWritten = false;
            for (auto const& [kind, function]: property.accessors)
            {
                auto const place = _places.find(function.target->id);
                if (place == _places.end())
                    continue;
                auto& known = place->second.value->effects;
                auto effects = known.value_or(ValueEffects {});
                auto const isGet = kind == syntax::AccessorKind::Get;
                auto const& type = isGet ? function.type : function.parameters.front().type;
                if (type)
                    effects.type = effectsOfType(*type);
                isWritten = isWritten || type != nullptr;
                (isGet ? effects.get : effects.set) =
                    LatentEffects { .own = effectsOfHalf(_file, *place->second.binding, function),
                                    .ofParameters = {} };
                known = std::move(effects);
            }
            // Only a module has to write the type. Without it, what a function in the value does is not
            // known.
            auto* const value = valueAt(property.accessors.front().function.target->id);
            if (isWritten || value == nullptr || !value->type)
                return;
            auto const count = countArrows(value->type->types, value->type->type);
            value->effects->type = {
                .arrows = std::vector<LatentEffects>(count, { .own = NotKnownEffects, .ofParameters = {} }),
                .shown = {},
            };
        }

        static void fill(std::vector<TypePart>& parts, std::vector<syntax::FieldDecl> const& fields)
        {
            for (auto const& [part, field]: std::views::zip(parts, fields))
                if (field.type)
                    part.effects = effectsOfType(*field.type);
        }

        void fill(syntax::TypeDecl const& declaration, std::string const& prefix) const
        {
            auto const type = _interface.types.find(prefix + declaration.name.name);
            if (type == _interface.types.end() || !type->second.parts)
                return;
            auto& known = type->second.parts->definition;
            auto const& written = declaration.definition;
            auto* const fields = std::get_if<std::vector<TypePart>>(&known);
            auto* const cases = std::get_if<std::vector<CaseParts>>(&known);
            auto* const conversion = std::get_if<ConversionParts>(&known);
            if (auto const* const record = std::get_if<syntax::RecordDecl>(&written); record && fields)
                fill(*fields, record->fields);
            else if (auto const* const all = std::get_if<syntax::UnionDecl>(&written); all && cases)
                for (auto const& [each, own]: std::views::zip(*cases, all->cases))
                    fill(each.parts, own.parts);
            else if (auto const* const alias = std::get_if<syntax::AliasDecl>(&written);
                     alias && conversion && alias->type)
                conversion->effects = effectsOfType(*alias->type);
        }

        ModuleInterface& _interface;
        TypedFile const& _file;
        std::unordered_map<syntax::NodeId, Place> _places; ///< By ResolvedBinding::node.
    };
} // namespace

ModuleInterface interfaceOf(TypedFile const& file,
                            std::string name,
                            ModuleExports const& imported,
                            Ownership const* ownership)
{
    auto interface = interfaceOf(file.resolved, std::move(name));
    auto const withModule = ModuleNamer { interface.name };
    for (auto& [valueName, value]: interface.values)
        if (auto const type = file.exports.find(valueName); type != file.exports.end())
            value.type = withModule(type->second);
    if (ownership != nullptr)
        for (auto const& [binding, valueName]:
             std::views::zip(file.resolved.bindings, interfaceNamesOf(file.resolved)))
            if (valueName && binding.kind != BindingKind::Setter)
            {
                auto const known = ownership->functions.find(binding.node);
                interface.values.at(*valueName).sources =
                    known == ownership->functions.end() ? ResultSources {} : known->second;
            }
    for (auto& [typeName, type]: interface.types)
        if (auto const* const kind = file.ownedKinds.find(
                typedtree::NamedType { .module = {}, .name = typeName, .arguments = {} });
            kind != nullptr)
        {
            type.kind = *kind;
            if (std::holds_alternative<TopLevelRef>(kind->function))
                type.kind->function = ImportRef { .module = interface.name, .name = kind->finishedBy };
        }
    for (auto& [typeName, type]: interface.types)
        if (auto const parts = file.declared.find(typeName); parts != file.declared.end())
            type.parts = withModule(parts->second);
    auto const filler = EffectFiller { interface, file };
    filler.fillFound();
    filler.fillWritten(file.resolved.file.statements);
    filler.fillOpen(openFactsOf(file, imported));
    for (auto const& module: imported | std::views::values)
        if (!std::ranges::contains(interface.imports, module))
            interface.imports.push_back(module);
    return interface;
}

} // namespace endo::frontend
