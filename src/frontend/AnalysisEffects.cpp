// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/AnalysisEffects.hpp>
#include <frontend/check/EffectPlaces.hpp>
#include <frontend/check/EffectScheme.hpp>
#include <frontend/check/Inference.hpp>
#include <frontend/check/OpenFacts.hpp>
#include <frontend/check/TypeConditions.hpp>
#include <frontend/syntax/LostNames.hpp>

namespace endo::frontend
{

namespace
{
    /// @return The effects in a type of which it is known that its variables can stand for any type.
    [[nodiscard]] EffectScheme withoutLimits(EffectScheme effects)
    {
        effects.shown.emplace();
        effects.kept.emplace();
        return effects;
    }

    /// A definition at the top level of a file: a name of a `let`, or a property.
    struct Definition
    {
        syntax::Let const* let {};               ///< The `let`; null for a property.
        syntax::Binding const* binding {};       ///< The part of it that has the name.
        syntax::PropertyDecl const* property {}; ///< The property; else null.
    };

    /// @param prefix The names of the inline modules around the statements, with a dot behind each.
    /// @param isMeant Gets the name of a definition with its modules, and its pattern or word.
    /// @return The last definition that is meant, which is the one that others see; nothing if there is none.
    template <typename IsMeant>
    [[nodiscard]] std::optional<Definition> findDefinition(std::span<syntax::StmtPtr const> statements,
                                                           std::string const& prefix,
                                                           IsMeant const& isMeant)
    {
        auto found = std::optional<Definition> {};
        // The last one counts, so the search goes on.
        for (auto const& statement: statements)
        {
            if (auto const* const let = std::get_if<syntax::Let>(&statement->node))
            {
                for (auto const& binding: let->bindings)
                    syntax::forEachName(*binding.target, [&](syntax::Pattern const& pattern) {
                        if (isMeant(prefix + std::get<syntax::NamePattern>(pattern.node).name, pattern.id))
                            found = Definition { .let = let, .binding = &binding };
                    });
            }
            else if (auto const* const property = std::get_if<syntax::PropertyDecl>(&statement->node))
            {
                for (auto const& accessor: property->accessors)
                    if (isMeant(prefix + property->name.name, accessor.function.target->id))
                        found = Definition { .property = property };
            }
            else if (auto const* const module = std::get_if<syntax::ModuleDecl>(&statement->node))
            {
                if (auto const* const block = std::get_if<syntax::Block>(&module->body->node))
                    if (auto const inner =
                            findDefinition(block->statements, prefix + module->name.name + ".", isMeant))
                        found = inner;
            }
        }
        return found;
    }

    /// The effects in the type of a definition, as far as its source tells them.
    struct WrittenEffects
    {
        std::optional<EffectScheme> type; ///< See SymbolFacts::type.
        /// Whether that is all but for what the body does. Otherwise it gives out functions of which nothing
        /// is written.
        bool isComplete = false;
    };

    /// @param own What the function itself does; does not matter for a value.
    [[nodiscard]] WrittenEffects writtenEffects(syntax::Binding const& binding,
                                                Scheme const& type,
                                                LatentEffects const& own)
    {
        auto const readAll = [&](syntax::TypePtr const& written, typedtree::TypeId id) {
            auto arrows = written ? effectsOfType(*written).arrows : std::vector<LatentEffects> {};
            return arrows.size() == countArrows(type.types, id) ? std::optional { std::move(arrows) }
                                                                : std::nullopt;
        };
        auto const wrap = [](std::vector<LatentEffects> arrows, bool isComplete) {
            return WrittenEffects { .type =
                                        EffectScheme { .arrows = std::move(arrows), .shown = {}, .kept = {} },
                                    .isComplete = isComplete };
        };
        auto const* const lambda = wholeLambdaOf(binding);
        auto const& parameters = lambda == nullptr ? binding.parameters : lambda->parameters;
        // The type in front of a value counts, also if that is a `fun`.
        if (parameters.empty() || (lambda != nullptr && binding.type))
        {
            auto arrows = readAll(binding.type, type.type);
            return arrows ? wrap(*std::move(arrows), true) : WrittenEffects {};
        }

        auto arrows = std::vector<LatentEffects> {};
        auto next = type.type;
        for (auto const index: std::views::iota(std::size_t { 0 }, parameters.size()))
        {
            auto const* const function = std::get_if<typedtree::FunctionType>(&type.types[next]);
            if (function == nullptr)
                return {};
            arrows.push_back(index + 1 == parameters.size() ? own : LatentEffects {});
            // Without `uses`, a parameter takes any function.
            auto const any = std::vector { static_cast<uint32_t>(index) };
            auto const count = countArrows(type.types, function->parameter);
            auto const* const written = parameters[index].type.get();
            auto head = effectsOfHead(std::span { &written, 1 }, nullptr, std::nullopt).arrows;
            if (head.size() == count + 1)
                for (auto& each: head | std::views::drop(1))
                    arrows.push_back({ .own = each.own,
                                       .ofParameters = each.ofParameters.empty() ? each.ofParameters : any });
            else
                arrows.insert(arrows.end(), count, LatentEffects { .own = {}, .ofParameters = any });
            next = function->result;
        }
        auto const result = readAll(lambda == nullptr ? binding.type : lambda->type, next);
        if (result)
            arrows.append_range(*result);
        else
            arrows.insert(arrows.end(), countArrows(type.types, next), LatentEffects {});
        return wrap(std::move(arrows), result.has_value());
    }

    [[nodiscard]] LatentEffects declaredIn(syntax::Binding const& binding)
    {
        return { .own = binding.clauses.uses ? effectsIn(*binding.clauses.uses) : typedtree::EffectSet {},
                 .ofParameters = {} };
    }

    /// Finds out what symbols do, by what they stand for.
    class SymbolFinder
    {
      public:
        SymbolFinder(Analysis const& analysis, Catalogue const& catalogue, Symbol const& symbol):
            _analysis { analysis },
            _catalogue { catalogue },
            _symbol { symbol },
            _type { analysis.typeOf(symbol) }
        {
        }

        [[nodiscard]] SymbolFacts find() const
        {
            if (_symbol.kind == SymbolKind::Field)
                return complete(ofField());
            if (!_symbol.target)
                return {};
            return std::visit(*this, *_symbol.target);
        }

        /// A local function has no EffectScheme, since all its uses share their effects.
        [[nodiscard]] SymbolFacts operator()(LocalRef const& /*ref*/) const
        {
            if (!_symbol.definition || !_type)
                return {};
            auto const places = EffectPlaces { _analysis.tree(), _analysis.typed().resolved.kind };
            for (auto const& definition: places.definitions())
                if (definition.binding->target->range == _symbol.definition->range)
                    return ofLocalDefinition(definition, places);
            auto const parameter =
                std::ranges::find_if(places.parameters(), [&](EffectParameter const& each) {
                    return isAtDefinition(each.pattern);
                });
            auto const holdsFunction = countArrows(_type->types, _type->type) > 0;
            if (parameter == places.parameters().end() || parameter->type == nullptr)
                return complete(holdsFunction ? std::nullopt : std::optional { withoutLimits({}) });
            auto facts = complete(withoutLimits(effectsOfType(*parameter->type)));
            // Without `uses`, a parameter takes any function.
            auto const* const function = std::get_if<syntax::FunctionType>(&parameter->type->node);
            if (holdsFunction && (function == nullptr || !function->uses))
                facts.furtherEffects = Answer::NotKnown;
            // That in the type of a parameter is a clause of the function by now, see liftConditions().
            auto const isLifted = std::ranges::contains(
                parameter->clauses->conditions, parameter->pattern, &syntax::Clause::self);
            facts.conditions = isLifted || hasCondition(*parameter->type) ? Answer::Yes : Answer::No;
            return facts;
        }

        [[nodiscard]] SymbolFacts operator()(TopLevelRef const& ref) const
        {
            auto const& file = _analysis.typed();
            // In a script, a later definition can have the same name, so only the node tells which one it is.
            auto const node = file.resolved.bindings[static_cast<std::size_t>(ref.binding)].node;
            auto const definition = findDefinition(
                _analysis.tree().statements, {}, [&](std::string const& /*name*/, syntax::NodeId each) {
                    return each == node;
                });
            if (!definition)
                return {};
            auto facts = written(*definition);
            auto const open = openFactsOf(file, _analysis.imported()).definitions.at(node);
            facts.undeclared = open.undeclared;
            facts.furtherEffects = open.furtherEffects;
            facts.conditions = open.conditions;
            facts.waitsForProof = open.waitsForProof;
            if (isPlainValue(*definition, file.effects.has_value()))
                facts.furtherEffects = Answer::No;
            if (!file.effects)
                return facts;
            if (definition->property != nullptr)
            {
                for (auto const& [kind, function]: definition->property->accessors)
                    if (auto const half = std::ranges::find(
                            file.resolved.bindings, function.target->id, &ResolvedBinding::node);
                        half != file.resolved.bindings.end())
                        (kind == syntax::AccessorKind::Get ? facts.get : facts.set) =
                            LatentEffects { .own = effectsOfHalf(file, *half, function), .ofParameters = {} };
                return facts;
            }
            auto const own = file.effects->definitions.find(node);
            if (own == file.effects->definitions.end())
                facts.furtherEffects = Answer::NotKnown;
            else
                facts.type = own->second;
            return facts;
        }

        [[nodiscard]] SymbolFacts operator()(ImportRef const& ref) const
        {
            auto const& modules = _analysis.modules().modules;
            auto const module = std::ranges::find(modules, ref.module, &ImportedModule::name);
            auto const* const interface = _analysis.moduleNamed(ref.module);
            if (module == modules.end() || interface == nullptr)
                return {};
            auto const definition = findDefinition(
                module->file.statements, {}, [&](std::string const& name, syntax::NodeId /*node*/) {
                    return name == ref.name;
                });
            auto const value = interface->values.find(ref.name);
            if (!definition || value == interface->values.end())
                return {};
            auto facts = written(*definition);
            facts.undeclared = value->second.undeclared;
            facts.furtherEffects = value->second.effects ? value->second.furtherEffects : Answer::NotKnown;
            facts.conditions = value->second.conditions;
            facts.waitsForProof = value->second.waitsForProof;
            if (isPlainValue(*definition, value->second.effects.has_value()))
                facts.furtherEffects = Answer::No;
            if (value->second.effects && definition->property == nullptr)
                facts.type = value->second.effects->type;
            return facts;
        }

        [[nodiscard]] SymbolFacts operator()(BuiltinRef const& ref) const
        {
            if (auto const* const property = _catalogue.findProperty(ref.name))
                return ofShellProperty(property->property.form);
            auto const* const function = _catalogue.findFunction(ref.name);
            // One that makes a text takes a ref too: a call of it has the effect `state` then.
            return function == nullptr ? SymbolFacts {} : complete(withoutLimits(function->effects));
        }

        [[nodiscard]] SymbolFacts operator()(CaseRef const& ref) const { return complete(ofCase(ref)); }

        /// Types, and what only conditions can use, have none that could be shown.
        template <typename Ref>
        [[nodiscard]] SymbolFacts operator()(Ref const& /*ref*/) const
        {
            return {};
        }

      private:
        /// @param type The effects in its type; nothing if they are not known.
        /// @return The facts about something of which that is all.
        [[nodiscard]] static SymbolFacts complete(std::optional<EffectScheme> type)
        {
            auto const further = type && !type->hasUnknownName ? Answer::No : Answer::NotKnown;
            return { .type = std::move(type),
                     .get = LatentEffects {},
                     .set = {},
                     .undeclared = {},
                     .furtherEffects = further,
                     .conditions = Answer::No,
                     .waitsForProof = Answer::No };
        }

        /// @param isExamined Whether its effects were looked for.
        /// @return Whether to read it does nothing, and it holds no function either that could do more than
        /// its
        ///         type says. Where nobody has looked, the type of a record counts.
        [[nodiscard]] bool isPlainValue(Definition const& definition, bool isExamined) const
        {
            return definition.property == nullptr && _type && countArrows(_type->types, _type->type) == 0
                   && (!isExamined || !canHoldFunction(_type->types, _type->type));
        }

        /// @return What the source says about a definition; the answers are left open.
        [[nodiscard]] SymbolFacts written(Definition const& definition) const
        {
            auto facts = SymbolFacts {};
            if (definition.property != nullptr)
            {
                for (auto const& [kind, function]: definition.property->accessors)
                {
                    auto const isGet = kind == syntax::AccessorKind::Get;
                    auto const& type = isGet ? function.type : function.parameters.front().type;
                    if (type && !facts.type)
                        facts.type = withoutLimits(effectsOfType(*type));
                    (isGet ? facts.get : facts.set) = declaredIn(function);
                    facts.hasUses = facts.hasUses || function.clauses.uses.has_value();
                }
                return facts;
            }
            // Who reads a variable sees each change of it, whatever else is known.
            if (definition.let->kind == syntax::LetKind::Mutable)
                facts.get = LatentEffects { .own = { typedtree::Effect::State }, .ofParameters = {} };
            facts.hasUses = definition.binding->clauses.uses.has_value();
            // The type of a whole pattern is not that of a name in it.
            if (_type && std::holds_alternative<syntax::NamePattern>(definition.binding->target->node))
                facts.type =
                    writtenEffects(*definition.binding, *_type, declaredIn(*definition.binding)).type;
            return facts;
        }

        /// To make a value does nothing, but the functions that it holds can have effects.
        [[nodiscard]] std::optional<EffectScheme> ofCase(CaseRef const& ref) const
        {
            // Each case of the language that is a function takes one value of any type.
            if (ref.type.module == BuiltinModule)
                return EffectScheme { .arrows = { LatentEffects {} },
                                      .shown = std::vector<uint32_t> {},
                                      .kept = std::vector<uint32_t> {} };
            auto const parts = partsOf(ref.type);
            auto const* const cases =
                parts ? std::get_if<std::vector<CaseParts>>(&parts->definition) : nullptr;
            if (cases == nullptr)
                return std::nullopt;
            auto const found = std::ranges::find(*cases, ref.name, &CaseParts::name);
            if (found == cases->end())
                return std::nullopt;
            auto effects = withoutLimits(EffectScheme {});
            for (auto const& part: found->parts)
            {
                effects.arrows.emplace_back();
                effects.arrows.append_range(part.effects.arrows);
                effects.hasUnknownName = effects.hasUnknownName || part.effects.hasUnknownName;
            }
            return effects;
        }

        [[nodiscard]] bool isAtDefinition(syntax::NodeId pattern) const
        {
            auto const names = _analysis.names();
            auto const found = std::ranges::lower_bound(names, _symbol.definition->range, {}, &NameAt::range);
            return found != names.end() && found->range == _symbol.definition->range
                   && found->node == pattern;
        }

        [[nodiscard]] SymbolFacts ofLocalDefinition(EffectDefinition const& definition,
                                                    EffectPlaces const& places) const
        {
            auto const& binding = *definition.binding;
            auto const& file = _analysis.typed();
            auto const& imported = _analysis.imported();
            // To read a value runs nothing.
            if (countArrows(_type->types, _type->type) == 0)
            {
                auto facts = complete(withoutLimits({}));
                if (canHoldFunction(_type->types, _type->type) && hasWrongEffects(file, binding))
                    facts.furtherEffects = Answer::NotKnown;
                return facts;
            }
            auto const open = openFactsOfLocal(
                file, imported, openFactsOf(file, imported), binding, definitionAround(binding, places));
            auto const* const body = bodyOf(binding);
            // Without a `uses`, what was found counts for who calls it.
            auto const own = binding.clauses.uses || body == nullptr
                                 ? declaredIn(binding)
                                 : LatentEffects { .own = body->effects.own, .ofParameters = {} };
            auto written = writtenEffects(binding, *_type, own);
            if (written.type)
            {
                written.type->shown = limitedIn(binding, body, &BodyEffects::shown);
                written.type->kept = limitedIn(binding, body, &BodyEffects::kept);
            }

            // The body of a value is only there if it is a `fun`.
            auto const isValue = binding.parameters.empty() && wholeLambdaOf(binding) == nullptr;
            auto const isExamined = isValue ? file.effects.has_value() : body != nullptr && !body->hasOthers;
            // Any function can be assigned to a variable, whatever the first one does.
            auto const hasFurther = definition.kind == syntax::LetKind::Mutable
                                    || (body != nullptr && reachesUndeclared(*body, own.own));
            auto const further = isExamined && written.isComplete ? open.furtherEffects : Answer::NotKnown;
            return { .type = std::move(written.type),
                     .get = LatentEffects {},
                     .set = {},
                     .hasUses = binding.clauses.uses.has_value(),
                     .undeclared = body == nullptr ? typedtree::EffectSet {} : undeclaredIn(*body, own.own),
                     .furtherEffects = hasFurther ? Answer::Yes : further,
                     .conditions = open.conditions,
                     .waitsForProof = open.waitsForProof };
        }

        /// @return What a function in the file does; null if that is not known.
        [[nodiscard]] BodyEffects const* bodyOf(syntax::Binding const& binding) const
        {
            auto const& effects = _analysis.typed().effects;
            if (!effects)
                return nullptr;
            auto const body = effects->bodies.find(binding.target->id);
            return body == effects->bodies.end() ? nullptr : &body->second;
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

        /// @param body What the function does; null if that is not known.
        /// @param variables Which of its variables: BodyEffects::shown or BodyEffects::kept.
        /// @return See EffectScheme::shown and EffectScheme::kept, only for its own variables.
        [[nodiscard]] std::optional<std::vector<uint32_t>> limitedIn(
            syntax::Binding const& binding,
            BodyEffects const* body,
            std::vector<uint32_t> BodyEffects::* variables) const
        {
            auto const& generics = _analysis.typed().generics;
            auto const known = generics.find(binding.target->id);
            if (known == generics.end())
                return std::vector<uint32_t> {};
            if (body == nullptr)
                return std::nullopt;
            // With variables of the function around it, the numbers are those of the whole definition.
            auto const& own = known->second.variables;
            auto const isRenumbered = _type->variables.size() == own.size();
            return body->*variables
                   | std::views::transform([&](uint32_t index) { return isRenumbered ? index : own[index]; })
                   | std::ranges::to<std::vector>();
        }

        /// Any function can be given to a property that takes one, so nothing is said about its type.
        [[nodiscard]] static SymbolFacts ofShellProperty(PropertyForm form)
        {
            auto const own = LatentEffects { .own = ShellPropertyEffects, .ofParameters = {} };
            auto const isFunction = form == PropertyForm::Function;
            auto facts = complete(isFunction ? std::nullopt : std::optional { withoutLimits({}) });
            facts.get = isFunction ? std::nullopt : std::optional { own };
            facts.set = form == PropertyForm::ReadOnly ? std::nullopt : std::optional { own };
            return facts;
        }

        [[nodiscard]] std::optional<EffectScheme> ofField() const
        {
            auto const parts = _symbol.owner ? partsOf(*_symbol.owner) : std::nullopt;
            auto const* const fields =
                parts ? std::get_if<std::vector<TypePart>>(&parts->definition) : nullptr;
            if (fields == nullptr)
                return std::nullopt;
            auto const found = std::ranges::find(*fields, _symbol.name, &TypePart::name);
            if (found == fields->end())
                return std::nullopt;
            return withoutLimits(found->effects);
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
        std::optional<Scheme> _type; ///< Its type as defined.
    };
} // namespace

SymbolFacts factsOfSymbol(Analysis const& analysis, Catalogue const& catalogue, Symbol const& symbol)
{
    return SymbolFinder { analysis, catalogue, symbol }.find();
}

} // namespace endo::frontend
