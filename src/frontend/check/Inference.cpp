// SPDX-License-Identifier: Apache-2.0
#include <cstdint>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/check/BuiltinSchemes.hpp>
#include <frontend/check/DeclaredTypes.hpp>
#include <frontend/check/Inference.hpp>
#include <frontend/check/Inferrer.hpp>
#include <frontend/check/OpenFacts.hpp>
#include <frontend/check/TypeErrors.hpp>
#include <frontend/check/TypeOutput.hpp>
#include <frontend/check/Unifier.hpp>
#include <frontend/syntax/LostNames.hpp>

namespace endo::frontend
{

TypedFile infer(ResolvedFile file,
                Catalogue const& catalogue,
                ModuleExports const& imported,
                Diagnostics& diagnostics)
{
    auto result = TypedFile { .resolved = std::move(file) };
    auto declared = DeclaredTypes {};
    auto unifier = Unifier { [&](TypeName const& type, TypeLimit limit) {
        return type.module == BuiltinModule ? builtinTypeMeets(catalogue, type, limit)
                                            : declared.meets(type, limit);
    } };
    auto errors = TypeErrors { unifier, result.resolved.misread };
    auto types = Inferrer { result.resolved, catalogue, imported, declared, unifier, errors }.run();
    writeTypes(result, types, declared, unifier, errors);
    result.commands = std::move(types.commands);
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
        explicit EffectFiller(ModuleInterface& interface): _interface { interface } {}

        /// The effects in declared types, and those of using a name. They stand in the source.
        void fillWritten(std::span<syntax::StmtPtr const> statements,
                         TypedFile const& file,
                         std::string const& prefix = {}) const
        {
            for (auto const& statement: statements)
            {
                if (auto const* const type = std::get_if<syntax::TypeDecl>(&statement->node))
                    fill(*type, prefix);
                else if (auto const* const property = std::get_if<syntax::PropertyDecl>(&statement->node))
                {
                    if (file.effects)
                        fill(*property, prefix);
                }
                else if (auto const* const let = std::get_if<syntax::Let>(&statement->node))
                    fill(*let, prefix);
                else if (auto const* const module = std::get_if<syntax::ModuleDecl>(&statement->node))
                {
                    if (auto const* const block = std::get_if<syntax::Block>(&module->body->node))
                        fillWritten(block->statements, file, prefix + module->name.name + ".");
                }
            }
        }

        /// The effects of functions and values, which the inference has found or read from their heads.
        void fillFound(TypedFile const& file) const
        {
            if (!file.effects)
                return;
            for (auto const& binding: file.resolved.bindings)
                if (auto const known = file.effects->definitions.find(binding.node);
                    known != file.effects->definitions.end())
                    _interface.values.at(binding.name).effects =
                        ValueEffects { .type = known->second, .get = {}, .set = {} };
        }

      private:
        /// Another file sees each change of a `let mut`. Reading any other name does nothing.
        void fill(syntax::Let const& let, std::string const& prefix) const
        {
            auto const reading = let.kind == syntax::LetKind::Mutable
                                     ? typedtree::EffectSet { typedtree::Effect::State }
                                     : typedtree::EffectSet {};
            for (auto const& binding: let.bindings)
                syntax::forEachName(*binding.target, [&](syntax::Pattern const& each) {
                    auto const& name = std::get<syntax::NamePattern>(each.node).name;
                    auto const value = _interface.values.find(prefix + name);
                    if (value != _interface.values.end() && value->second.effects)
                        value->second.effects->get = LatentEffects { .own = reading, .ofParameters = {} };
                });
        }

        void fill(syntax::PropertyDecl const& property, std::string const& prefix) const
        {
            auto effects = ValueEffects {};
            for (auto const& [kind, function]: property.accessors)
            {
                auto const isGet = kind == syntax::AccessorKind::Get;
                auto const& type = isGet ? function.type : function.parameters.front().type;
                if (type)
                    effects.type = effectsOfType(*type);
                (isGet ? effects.get : effects.set) =
                    LatentEffects { .own = function.clauses.uses ? effectsIn(*function.clauses.uses)
                                                                 : typedtree::EffectSet {},
                                    .ofParameters = {} };
            }
            _interface.values.at(prefix + property.name.name).effects = std::move(effects);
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
    };
} // namespace

ModuleInterface interfaceOf(TypedFile const& file, std::string name, ModuleExports const& imported)
{
    auto interface = interfaceOf(file.resolved, std::move(name));
    auto const withModule = ModuleNamer { interface.name };
    for (auto& [valueName, value]: interface.values)
        if (auto const type = file.exports.find(valueName); type != file.exports.end())
            value.type = withModule(type->second);
    for (auto& [typeName, type]: interface.types)
        if (auto const parts = file.declared.find(typeName); parts != file.declared.end())
            type.parts = withModule(parts->second);
    auto const filler = EffectFiller { interface };
    filler.fillFound(file);
    filler.fillWritten(file.resolved.file.statements, file);
    for (auto const& [valueName, facts]: openFactsOf(file, imported).names)
        if (auto const value = interface.values.find(valueName); value != interface.values.end())
        {
            value->second.conditions = facts.conditions;
            value->second.waitsForProof = facts.waitsForProof;
            value->second.undeclared = facts.undeclared;
            value->second.furtherEffects = facts.furtherEffects;
        }
    for (auto const& module: imported | std::views::values)
        if (!std::ranges::contains(interface.imports, module))
            interface.imports.push_back(module);
    return interface;
}

} // namespace endo::frontend
