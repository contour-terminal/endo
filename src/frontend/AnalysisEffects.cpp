// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstddef>
#include <ranges>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/AnalysisEffects.hpp>
#include <frontend/check/EffectPlaces.hpp>
#include <frontend/check/EffectScheme.hpp>
#include <frontend/check/Inference.hpp>
#include <frontend/check/OpenFacts.hpp>
#include <frontend/check/TypeConditions.hpp>

namespace endo::frontend
{

namespace
{
    /// @return Effects in a type of which it is known that no variable of it is made a text of.
    [[nodiscard]] EffectScheme withoutTexts(std::vector<LatentEffects> arrows)
    {
        return { .arrows = std::move(arrows), .shown = std::vector<uint32_t> {} };
    }

    /// Finds out what symbols do, by what they stand for.
    class SymbolFinder
    {
      public:
        SymbolFinder(Analysis const& analysis, Catalogue const& catalogue, Symbol const& symbol):
            _analysis { analysis }, _catalogue { catalogue }, _symbol { symbol }
        {
        }

        [[nodiscard]] SymbolFacts find() const
        {
            if (_symbol.kind == SymbolKind::Field)
                return plain(ofField());
            if (!_symbol.target)
                return {};
            return std::visit(*this, *_symbol.target);
        }

        /// A local function has no EffectScheme, since all its uses share their effects.
        [[nodiscard]] SymbolFacts operator()(LocalRef const& /*ref*/) const
        {
            auto const type = _analysis.typeOf(_symbol);
            if (!_symbol.definition || !type)
                return {};
            auto const places = placesInFile();
            for (auto const& definition: places.definitions())
                if (definition.binding->target->range == _symbol.definition->range)
                    return ofLocalDefinition(*definition.binding, *type, places);
            auto const isIt = [&](EffectParameter const& parameter) {
                return isAtDefinition(parameter.pattern);
            };
            auto const parameter = std::ranges::find_if(places.parameters(), isIt);
            if (parameter == places.parameters().end() || parameter->type == nullptr)
                return plain(std::nullopt);
            // Without `uses`, a parameter takes any function.
            auto const* const function = std::get_if<syntax::FunctionType>(&parameter->type->node);
            auto facts = plain(std::nullopt);
            if (function != nullptr && function->uses)
                facts.effects = ofType(withoutTexts(effectsOfType(*parameter->type).arrows));
            facts.conditions = hasCondition(*parameter->type) ? Answer::Yes : Answer::No;
            return facts;
        }

        [[nodiscard]] SymbolFacts operator()(TopLevelRef const& ref) const
        {
            auto const& file = _analysis.typed();
            auto const& binding = file.resolved.bindings[static_cast<std::size_t>(ref.binding)];
            auto const interface = interfaceOf(file, {}, _analysis.imported());
            auto const value = interface.values.find(binding.name);
            if (value == interface.values.end())
                return {};
            auto facts = factsIn(value->second);
            if (!file.effects)
                facts.effects.reset();
            else if (_symbol.kind == SymbolKind::Property)
                facts.effects = facts.effects.and_then(
                    [&](ValueEffects const& each) { return ofProperty(binding, each); });
            else if (facts.effects)
            {
                // The interface has only the last definition of a name.
                auto const own = file.effects->definitions.find(binding.node);
                if (own == file.effects->definitions.end())
                    facts.effects.reset();
                else
                    facts.effects->type = own->second;
            }
            return facts;
        }

        [[nodiscard]] SymbolFacts operator()(ImportRef const& ref) const
        {
            auto const* const module = _analysis.moduleNamed(ref.module);
            if (module == nullptr)
                return {};
            auto const value = module->values.find(ref.name);
            return value == module->values.end() ? SymbolFacts {} : factsIn(value->second);
        }

        [[nodiscard]] SymbolFacts operator()(BuiltinRef const& ref) const
        {
            if (auto const* const property = _catalogue.findProperty(ref.name))
                return plain(ofShellProperty(property->property.form));
            auto const* const function = _catalogue.findFunction(ref.name);
            if (function == nullptr)
                return {};
            // One that makes a text takes a ref too: a call of it has the effect `state` then.
            return plain(ofType(withoutTexts(function->effects.arrows)));
        }

        [[nodiscard]] SymbolFacts operator()(CaseRef const& ref) const { return plain(ofCase(ref)); }

        /// Types, and what only conditions can use, have none that could be shown.
        template <typename Ref>
        [[nodiscard]] SymbolFacts operator()(Ref const& /*ref*/) const
        {
            return {};
        }

      private:
        /// @return The facts about something that has no conditions and does not wait for a proof.
        [[nodiscard]] static SymbolFacts plain(std::optional<ValueEffects> effects)
        {
            return { .effects = std::move(effects), .conditions = Answer::No, .waitsForProof = Answer::No };
        }

        [[nodiscard]] static SymbolFacts factsIn(ModuleValue const& value)
        {
            return { .effects = value.effects,
                     .conditions = value.conditions,
                     .waitsForProof = value.waitsForProof };
        }

        /// To make a value does nothing, but the functions that it holds can have effects.
        [[nodiscard]] std::optional<ValueEffects> ofCase(CaseRef const& ref) const
        {
            // Each case of the language that is a function takes one value of any type.
            if (ref.type.module == BuiltinModule)
                return ofType(withoutTexts({ LatentEffects {} }));
            auto const parts = partsOf(ref.type);
            auto const* const cases =
                parts ? std::get_if<std::vector<CaseParts>>(&parts->definition) : nullptr;
            if (cases == nullptr)
                return std::nullopt;
            auto const found = std::ranges::find(*cases, ref.name, &CaseParts::name);
            if (found == cases->end())
                return std::nullopt;
            auto arrows = std::vector<LatentEffects> {};
            for (auto const& part: found->parts)
            {
                arrows.emplace_back();
                arrows.append_range(part.effects.arrows);
            }
            return ofType(withoutTexts(std::move(arrows)));
        }

        [[nodiscard]] static ValueEffects ofType(EffectScheme type)
        {
            return { .type = std::move(type), .get = LatentEffects {}, .set = {} };
        }

        [[nodiscard]] EffectPlaces placesInFile() const
        {
            return { _analysis.tree(), _analysis.typed().resolved.kind };
        }

        [[nodiscard]] bool isAtDefinition(syntax::NodeId pattern) const
        {
            auto const names = _analysis.names();
            auto const found = std::ranges::lower_bound(names, _symbol.definition->range, {}, &NameAt::range);
            return found != names.end() && found->range == _symbol.definition->range
                   && found->node == pattern;
        }

        /// @return What a function declares, or else what it does.
        [[nodiscard]] std::optional<LatentEffects> ofBody(syntax::Binding const& binding) const
        {
            if (binding.clauses.uses)
                return LatentEffects { .own = effectsIn(*binding.clauses.uses), .ofParameters = {} };
            auto const& effects = _analysis.typed().effects;
            if (!effects)
                return std::nullopt;
            auto const body = effects->bodies.find(binding.target->id);
            if (body == effects->bodies.end() || body->second.hasOthers)
                return std::nullopt;
            return LatentEffects { .own = body->second.effects.own, .ofParameters = {} };
        }

        [[nodiscard]] SymbolFacts ofLocalDefinition(syntax::Binding const& binding,
                                                    Scheme const& type,
                                                    EffectPlaces const& places) const
        {
            auto const& file = _analysis.typed();
            auto const& imported = _analysis.imported();
            auto const arrows = countArrows(type.types, type.type);
            // To read a value runs nothing.
            if (arrows == 0)
                return plain(std::nullopt);
            auto const open = openFactsOfLocal(
                file, imported, openFactsOf(file, imported), binding, definitionAround(binding, places));
            return { .effects = ofLocalFunction(binding, type, arrows),
                     .conditions = open.conditions,
                     .waitsForProof = open.waitsForProof };
        }

        /// @return The definition at the top level that a local one is in; null if it is in other code.
        [[nodiscard]] syntax::Binding const* definitionAround(syntax::Binding const& local,
                                                              EffectPlaces const& places) const
        {
            auto const& bindings = _analysis.typed().resolved.bindings;
            for (auto const& definition: places.definitions())
                if (auto const& around = *definition.binding;
                    startOf(around.range) <= startOf(local.range) && endOf(local.range) <= endOf(around.range)
                    && std::ranges::contains(bindings, around.target->id, &ResolvedBinding::node))
                    return &around;
            return nullptr;
        }

        /// @param arrows The number of arrows in its type.
        [[nodiscard]] std::optional<ValueEffects> ofLocalFunction(syntax::Binding const& binding,
                                                                  Scheme const& type,
                                                                  std::size_t arrows) const
        {
            auto const* const lambda = wholeLambdaOf(binding);
            // Nothing says what the functions do that it takes or returns.
            if (arrows != (lambda == nullptr ? binding.parameters : lambda->parameters).size())
                return std::nullopt;
            auto const own = ofBody(binding);
            auto shown = shownIn(binding, type);
            if (!own || !shown)
                return std::nullopt;
            auto scheme =
                EffectScheme { .arrows = std::vector<LatentEffects>(arrows), .shown = std::move(shown) };
            scheme.arrows.back() = *own;
            return ofType(std::move(scheme));
        }

        /// @param type Its type, as Analysis::typeOf() gives it.
        /// @return See EffectScheme::shown, only for its own variables; nothing if it is not known.
        [[nodiscard]] std::optional<std::vector<uint32_t>> shownIn(syntax::Binding const& binding,
                                                                   Scheme const& type) const
        {
            auto const& file = _analysis.typed();
            auto const generics = file.generics.find(binding.target->id);
            if (generics == file.generics.end())
                return std::vector<uint32_t> {};
            if (!file.effects)
                return std::nullopt;
            auto const body = file.effects->bodies.find(binding.target->id);
            if (body == file.effects->bodies.end())
                return std::nullopt;
            // With variables of the function around it, the numbers are those of the whole definition.
            auto const& own = generics->second.variables;
            auto const isRenumbered = type.variables.size() == own.size();
            return body->second.shown
                   | std::views::transform([&](uint32_t index) { return isRenumbered ? index : own[index]; })
                   | std::ranges::to<std::vector>();
        }

        /// @param written What the interface of the file says about it, which is only what is declared.
        [[nodiscard]] std::optional<ValueEffects> ofProperty(ResolvedBinding const& property,
                                                             ValueEffects const& written) const
        {
            auto effects = ValueEffects { .type = written.type, .get = {}, .set = {} };
            auto const places = placesInFile();
            for (auto const& half: _analysis.typed().resolved.bindings)
            {
                if (half.name != property.name)
                    continue;
                auto const definition =
                    std::ranges::find_if(places.definitions(), [&](EffectDefinition const& each) {
                        return each.binding->target->id == half.node;
                    });
                auto const found =
                    definition == places.definitions().end() ? std::nullopt : ofBody(*definition->binding);
                if (!found)
                    return std::nullopt;
                (half.kind == BindingKind::Getter ? effects.get : effects.set) = found;
            }
            return effects;
        }

        [[nodiscard]] static ValueEffects ofShellProperty(PropertyForm form)
        {
            auto const own = LatentEffects { .own = ShellPropertyEffects, .ofParameters = {} };
            return { .type = withoutTexts({}),
                     .get = form == PropertyForm::Function ? std::nullopt : std::optional { own },
                     .set = form == PropertyForm::ReadOnly ? std::nullopt : std::optional { own } };
        }

        [[nodiscard]] std::optional<ValueEffects> ofField() const
        {
            auto const parts = _symbol.owner ? partsOf(*_symbol.owner) : std::nullopt;
            auto const* const fields =
                parts ? std::get_if<std::vector<TypePart>>(&parts->definition) : nullptr;
            if (fields == nullptr)
                return std::nullopt;
            auto const found = std::ranges::find(*fields, _symbol.name, &TypePart::name);
            if (found == fields->end())
                return std::nullopt;
            return ofType(withoutTexts(found->effects.arrows));
        }

        /// @return What a type is made of, with effects; nothing if it is not known, or built in.
        [[nodiscard]] std::optional<TypeParts> partsOf(TypeRef const& type) const
        {
            auto const partsIn = [&](ModuleInterface const& interface) -> std::optional<TypeParts> {
                auto const found = interface.types.find(type.name);
                return found == interface.types.end() ? std::nullopt : found->second.parts;
            };
            // TypedFile::declared has no effects.
            if (type.module.empty())
                return partsIn(interfaceOf(_analysis.typed(), {}, _analysis.imported()));
            auto const* const module = _analysis.moduleNamed(type.module);
            return module == nullptr ? std::nullopt : partsIn(*module);
        }

        Analysis const& _analysis;
        Catalogue const& _catalogue;
        Symbol const& _symbol;
    };
} // namespace

SymbolFacts factsOfSymbol(Analysis const& analysis, Catalogue const& catalogue, Symbol const& symbol)
{
    return SymbolFinder { analysis, catalogue, symbol }.find();
}

} // namespace endo::frontend
