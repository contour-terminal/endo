// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstddef>
#include <format>
#include <functional>
#include <map>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/SourcePosition.hpp>
#include <frontend/check/ClosestName.hpp>
#include <frontend/check/EffectFixes.hpp>
#include <frontend/check/EffectMessages.hpp>
#include <frontend/check/EffectPlaces.hpp>
#include <frontend/check/EffectRules.hpp>
#include <frontend/check/EffectScheme.hpp>

namespace endo::frontend
{

namespace
{
    using typedtree::Effect;
    using typedtree::EffectSet;

    /// @return What a `uses` allows; without one nothing.
    [[nodiscard]] EffectSet allowedBy(std::optional<syntax::EffectList> const& uses)
    {
        return uses ? typedtree::withImplied(effectsIn(*uses)) : EffectSet {};
    }

    /// Collects the entries of an EffectScheme that belong to functions which a value of the type gives out,
    /// in contrast to those that it is given.
    class GivenArrows
    {
      public:
        explicit GivenArrows(typedtree::TypeTable const& types): _types { types } {}

        /// @return The numbers of the entries.
        [[nodiscard]] std::vector<std::size_t> of(typedtree::TypeId type) &&
        {
            visit(type, Side::Given);
            return std::move(_found);
        }

      private:
        enum class Side : uint8_t
        {
            Given,
            Taken,
        };

        // Types are not deeper than expressions.
        void visit(typedtree::TypeId id, Side side)
        {
            auto const& type = _types[id];
            if (auto const* const function = std::get_if<typedtree::FunctionType>(&type))
            {
                if (side == Side::Given)
                    _found.push_back(_next);
                ++_next;
                visit(function->parameter, side == Side::Given ? Side::Taken : Side::Given);
                visit(function->result, side);
                return;
            }
            for (auto const part: partsOf(type))
                visit(part, side);
        }

        typedtree::TypeTable const& _types;
        std::vector<std::size_t> _found;
        std::size_t _next = 0;
    };

    /// @return A type in which all functions that it gives out have some effects.
    [[nodiscard]] std::string typeWith(TypedFile const& file, typedtree::TypeId type, EffectSet effects)
    {
        auto written = EffectScheme { .arrows = std::vector<LatentEffects>(countArrows(file.types, type)) };
        for (auto const index: GivenArrows { file.types }.of(type))
            written.arrows[index].own = effects;
        auto text = toString(Scheme { .types = file.types, .type = type, .variables = {} }, written);
        auto const isFunction = std::holds_alternative<typedtree::FunctionType>(file.types[type]);
        // Without `uses`, a parameter takes any function.
        return isFunction && effects.empty() ? text + " uses none" : text;
    }

    [[nodiscard]] std::string hintForName(std::string const& name)
    {
        auto parts = std::string {};
        auto closest = ClosestName { name };
        for (auto const& info: typedtree::EffectInfos)
        {
            closest.consider(info.name);
            if (info.name.starts_with(name + "."))
                parts += std::format("{}{}", parts.empty() ? "" : " or ", info.name);
        }
        if (!parts.empty())
            return "write " + parts;
        return closest.best().empty() ? std::string {} : std::format("did you mean '{}'?", closest.best());
    }

    /// @param effect A name in a `uses` that no effect has.
    [[nodiscard]] Diagnostic unknownEffect(syntax::Effect const& effect, Severity severity)
    {
        return { .severity = severity,
                 .message = std::format("unknown effect '{}'", effect.name),
                 .file = {},
                 .range = effect.range,
                 .hint = hintForName(effect.name) };
    }

    /// Checks one file.
    class EffectRules
    {
      public:
        /// @param reports Receives what is found. All parameters must outlive this object.
        EffectRules(RuleInput const& input,
                    EffectsOfFile const& effects,
                    Endings const& endings,
                    EffectPlace place,
                    ImportedModules modules,
                    Reports& reports):
            _file { input.file },
            _syntax { input.file.resolved.file },
            _effects { effects },
            _endings { endings },
            _place { place },
            _modules { modules },
            _places { _syntax, input.file.resolved.kind },
            _reports { reports }
        {
        }

        void run() &&
        {
            if (_place != EffectPlace::SessionPart)
                checkNamesOfFile();
            for (auto const* const list: _places.lists())
                checkNames(*list);
            _idle = findOut();
            for (auto const& definition: _places.definitions())
            {
                if (definition.binding->parameters.empty())
                    checkValue(definition);
                checkFunction(definition);
            }
            for (auto const& part: _places.parts())
                checkPart(part);
            checkTopLevel();
            checkMismatches();
            checkNotKnown();
            _known.clear();
            for (auto& declaration: _declarations)
                report(declaration);
            correctCallers();
            for (auto& [diagnostic, notes]: _found)
                _reports.add(std::move(diagnostic), std::move(notes));
        }

        /// See checkTopLevelEffects().
        void runTopLevel() &&
        {
            checkNamesOfFile();
            _idle = findOut();
            // What functions lack counts for the correction, but is reported already.
            for (auto const& definition: _places.definitions())
                checkFunction(definition);
            checkTopLevel();
            _known.clear();
            for (auto const& declaration: _declarations)
                if (!declaration.definition)
                    report(declaration);
            for (auto& [diagnostic, notes]: _found)
                _reports.add(std::move(diagnostic), std::move(notes));
        }

      private:
        /// Something to report.
        struct Finding
        {
            Diagnostic diagnostic;
            std::vector<Diagnostic> notes;
        };

        /// The code that declares something.
        struct Declaration
        {
            BodyEffects const& body;                                  ///< What it does.
            std::optional<syntax::EffectList> const& uses;            ///< What it declares.
            IdleEffects idle {};                                      ///< What happens to more than it does.
            std::function<CorrectedUses(EffectSet needed)> corrected; ///< Corrects what it declares.
            std::string who;                                          ///< Its name in messages.
            std::string_view place;                                   ///< Where to write, if not known.
            SourceRange range;                                        ///< Where to report it.
            std::optional<syntax::NodeId> definition; ///< The function; nothing for the top-level code.
            EffectSet missing;                        ///< What it does and does not declare.
        };

        /// An error about a function that declares too little.
        struct Mistake
        {
            EffectSet missing;                  ///< What it lacks, with what that implies.
            bool canWiden = false;              ///< Whether a fix can add it.
            std::optional<std::size_t> finding; ///< Its number in `_found`, as soon as it is there.
        };

        /// An effect of a function.
        using EffectOf = std::pair<syntax::NodeId, Effect>;

        // {{{ What the rules need to know first

        /// Looks at all functions before the first one is compared.
        /// @return What happens to effects that nothing seems to use. While something else is wrong, that can
        ///         hide who uses them.
        [[nodiscard]] IdleEffects findOut()
        {
            for (auto const& definition: _places.definitions())
            {
                auto const& uses = definition.binding->clauses.uses;
                auto const id = definition.binding->target->id;
                _definitions.emplace(id, &definition);
                if (uses)
                    _declared.emplace(id, allowedBy(uses));
                // What stands there instead of a wrong name is not known, so that error is enough.
                if (uses && hasUnknownName(*uses))
                    _mistakes.emplace(
                        id,
                        Mistake { .missing = typedtree::withImplied(NotKnownEffects) - _declared.at(id),
                                  .finding = {} });
                if (findBody(definition) != nullptr)
                    _byStart.emplace(startOf(definition.binding->range), &definition);
            }
            for (auto const& body: _effects.bodies | std::views::values)
                addEndless(body);
            addEndless(_effects.main);
            findCircles();
            auto const isError = [](Finding const& each) {
                return each.diagnostic.severity == Severity::Error;
            };
            auto const isAllKnown = std::ranges::none_of(_found, isError) && _effects.mismatches.empty()
                                    && _effects.notKnown.empty() && _modules == ImportedModules::Right
                                    && std::ranges::none_of(_places.lists(), [](auto const* list) {
                                           return hasUnknownName(*list);
                                       });
            return isAllKnown ? IdleEffects::Removed : IdleEffects::Kept;
        }

        /// @return Whether a definition has to say itself that it may never end: a function does. That of a
        ///         `let f = fun …` can stand in its type, which is checked elsewhere if it is written or has
        ///         to be.
        [[nodiscard]] bool mustEnd(EffectDefinition const& definition) const
        {
            auto const& binding = *definition.binding;
            // A typed line declares nothing, but what it declares has to be right.
            if (_place == EffectPlace::TypedLine)
                return binding.clauses.uses.has_value();
            return !binding.parameters.empty() || (!binding.type && definition.reach != Reach::Exported);
        }

        /// @return The loop or recursion because of which a body itself may never end; null if it is another
        ///         function that may not.
        [[nodiscard]] static EffectCause const* repetitionIn(BodyEffects const& body)
        {
            auto const cause = std::ranges::find(body.causes, Effect::Diverge, &EffectCause::effect);
            return cause != body.causes.end() && !cause->through
                           && EffectReason { .effects = {}, .cause = *cause }.isEndless()
                       ? &*cause
                       : nullptr;
        }

        /// @return The function whose text has a loop or recursion: it can stand in a `fun` that another one
        ///         calls. Nothing if it belongs to the top-level code, or to a value whose type says it.
        [[nodiscard]] EffectDefinition const* ownerOf(SourceRange const& repetition) const
        {
            auto const behind = _byStart.upper_bound(startOf(repetition));
            for (auto const* const each: std::ranges::subrange { _byStart.begin(), behind }
                                             | std::views::reverse | std::views::values)
                if (isWithin(repetition, each->binding->range))
                    return mustEnd(*each) ? each : nullptr;
            return nullptr;
        }

        /// @return Whether a `uses` has the word `diverge`. That `process` implies it is about the programs
        /// that
        ///         run, and not about a loop or recursion of the function's own.
        [[nodiscard]] static bool saysDiverge(std::optional<syntax::EffectList> const& uses)
        {
            return uses && effectsIn(*uses).contains(Effect::Diverge);
        }

        /// Notes the function that has a loop or recursion which may never end, if it does not say so.
        void addEndless(BodyEffects const& body)
        {
            auto const* const repetition = repetitionIn(body);
            auto const* const owner = repetition == nullptr ? nullptr : ownerOf(repetition->range);
            if (owner == nullptr || saysDiverge(owner->binding->clauses.uses))
                return;
            auto const id = owner->binding->target->id;
            _endless.emplace(id, id);
            // The first one in the source, whatever the order of the bodies.
            auto const [cause, isNew] = _repetitions.try_emplace(id, *repetition);
            if (!isNew && repetition->range < cause->second.range)
                cause->second = *repetition;
        }

        /// Functions that call each other are one mistake. It is reported at the first one.
        void findCircles()
        {
            auto firstOf = std::unordered_map<syntax::NodeId, syntax::NodeId> {};
            for (auto const& definition: _places.definitions())
            {
                auto const id = definition.binding->target->id;
                auto const endless = _endless.find(id);
                auto const ending = _endings.functions.find(id);
                if (endless == _endless.end() || ending == _endings.functions.end() || !ending->second.circle)
                    continue;
                endless->second = firstOf.try_emplace(*ending->second.circle, id).first->second;
                if (endless->second != id)
                    _others[endless->second].push_back(id);
            }
        }

        [[nodiscard]] static bool hasUnknownName(syntax::EffectList const& list)
        {
            return !std::ranges::all_of(
                list.effects, [](auto const& each) { return typedtree::effectNamed(each.name).has_value(); });
        }

        /// Follows an effect to the function that has it without saying so.
        /// @param id The function to begin with.
        /// @return That function; nothing if each one says what it does.
        [[nodiscard]] std::optional<syntax::NodeId> mistakeBehind(syntax::NodeId id, Effect effect)
        {
            auto way = std::vector<EffectOf> {};
            auto found = std::optional<syntax::NodeId> {};
            for (auto next = std::optional { id }; next;)
            {
                auto const [known, isNew] = _known.try_emplace({ *next, effect }, std::nullopt);
                if (!isNew)
                {
                    found = known->second;
                    break;
                }
                way.push_back(known->first);
                if (hasMistake(*next, effect))
                {
                    found = next;
                    break;
                }
                next = causeBehind(*next, effect);
            }
            for (auto const& each: way)
                _known[each] = found;
            // All of a circle are reported at one of them.
            if (effect == Effect::Diverge && found)
                if (auto const endless = _endless.find(*found); endless != _endless.end())
                    return endless->second;
            return found;
        }

        [[nodiscard]] bool hasMistake(syntax::NodeId id, Effect effect) const
        {
            if (effect == Effect::Diverge && _endless.contains(id))
                return true;
            auto const mistake = _mistakes.find(id);
            return mistake != _mistakes.end() && mistake->second.missing.contains(effect);
        }

        /// @return The function that brings an effect into another one, unless that one declares it.
        [[nodiscard]] std::optional<syntax::NodeId> causeBehind(syntax::NodeId id, Effect effect) const
        {
            auto const declared = _declared.find(id);
            auto const body = _effects.bodies.find(id);
            if (body == _effects.bodies.end()
                || (declared != _declared.end() && declared->second.contains(effect)))
                return std::nullopt;
            return bringerOf(body->second, effect);
        }

        /// @return The function that brings an effect into a body; nothing if it has the effect on its own.
        [[nodiscard]] std::optional<syntax::NodeId> bringerOf(BodyEffects const& body, Effect effect) const
        {
            if (effect == Effect::Diverge)
                if (auto const* const repetition = repetitionIn(body))
                {
                    auto const* const owner = ownerOf(repetition->range);
                    return owner == nullptr ? std::nullopt : std::optional { owner->binding->target->id };
                }
            auto const cause = std::ranges::find(body.causes, effect, &EffectCause::effect);
            return cause == body.causes.end() ? std::nullopt : cause->through;
        }

        /// @return The function whose mistake brings an effect into a body; nothing if there is none, also if
        ///         the body has it on its own.
        [[nodiscard]] std::optional<syntax::NodeId> mistakeIn(BodyEffects const& body, Effect effect)
        {
            auto const bringer = bringerOf(body, effect);
            return bringer ? mistakeBehind(*bringer, effect) : std::nullopt;
        }

        // }}}
        // {{{ Names

        /// @return Whether the prompt runs the file whatever it declares, since a shell has to start.
        [[nodiscard]] bool isLoaded() const noexcept
        {
            return _place == EffectPlace::LoadedSession || _place == EffectPlace::SessionPart;
        }

        /// Looks at the `uses` in front of the first statement.
        void checkNamesOfFile()
        {
            if (!_syntax.uses)
                return;
            checkNames(*_syntax.uses);
        }

        void checkNames(syntax::EffectList const& list)
        {
            auto seen = EffectSet {};
            auto const* previous = static_cast<syntax::Effect const*>(nullptr);
            for (auto const& each: list.effects)
            {
                auto const effect = typedtree::effectNamed(each.name);
                if (!effect)
                    // What has such a `uses` counts as if it could do anything, so a loaded file can run.
                    _found.push_back(
                        { .diagnostic = unknownEffect(each, isLoaded() ? Severity::Warning : Severity::Error),
                          .notes = {} });
                else if (seen.contains(*effect))
                    _found.push_back(
                        { .diagnostic = { .severity = Severity::Warning,
                                          .message = std::format("{} is declared twice", each.name),
                                          .file = {},
                                          .range = each.range,
                                          .hint = "remove one of them",
                                          .fix = withoutEffect(list, *previous, each) },
                          .notes = {} });
                else
                    seen = seen | EffectSet { *effect };
                previous = &each;
            }
        }

        /// @return What takes a repeated effect out of a list, unless a comment stands in there.
        [[nodiscard]] std::vector<TextEdit> withoutEffect(syntax::EffectList const& list,
                                                          syntax::Effect const& previous,
                                                          syntax::Effect const& repeated) const
        {
            if (!canWiden(list, _syntax.comments))
                return {};
            return { { .range = { .line = previous.range.endLine,
                                  .column = previous.range.endColumn,
                                  .endLine = repeated.range.endLine,
                                  .endColumn = repeated.range.endColumn },
                       .text = {} } };
        }

        // }}}
        // {{{ Functions and the top-level code

        /// @return What a function does.
        [[nodiscard]] BodyEffects const* findBody(EffectDefinition const& definition) const
        {
            auto const body = _effects.bodies.find(definition.binding->target->id);
            return body == _effects.bodies.end() ? nullptr : &body->second;
        }

        /// @param body What some code does.
        /// @param allowed What it declares.
        /// @return What it does and does not declare. What may never end is reported there, and not at its
        ///         callers.
        [[nodiscard]] EffectSet missingIn(BodyEffects const& body, EffectSet allowed)
        {
            auto const missing = body.effects.own - allowed;
            return missing.contains(Effect::Diverge) && mistakeIn(body, Effect::Diverge)
                       ? missing - EffectSet { Effect::Diverge }
                       : missing;
        }

        /// Compares a function that declares its effects or has to, and one that may never end.
        void checkFunction(EffectDefinition const& definition)
        {
            auto const& binding = *definition.binding;
            auto const id = binding.target->id;
            auto const* const body = findBody(definition);
            auto const mustDeclare = definition.reach == Reach::Exported && !binding.parameters.empty();
            auto const endless = _endless.find(id);
            auto const isEndless = endless != _endless.end();
            if (body == nullptr || (!binding.clauses.uses && !mustDeclare && !isEndless)
                || (binding.clauses.uses && hasUnknownName(*binding.clauses.uses)))
                return;
            auto missing =
                binding.clauses.uses || mustDeclare
                    ? missingIn(*body, allowedBy(binding.clauses.uses)) - EffectSet { Effect::Diverge }
                    : EffectSet {};
            auto const isDivergeMissing =
                isEndless ? endless->second == id
                          : missingIn(*body, allowedBy(binding.clauses.uses)).contains(Effect::Diverge);
            if (isDivergeMissing)
                missing = missing | EffectSet { Effect::Diverge };
            // It has to be said, also if another effect implies it.
            auto const ownDiverge =
                isEndless && isDivergeMissing ? EffectSet { Effect::Diverge } : EffectSet {};
            auto const idle = definition.reach == Reach::Exported ? IdleEffects::Kept : _idle;
            declare({ .body = *body,
                      .uses = binding.clauses.uses,
                      .idle = idle,
                      .corrected =
                          [this, &definition, idle](EffectSet needed) {
                              return definition.binding->parameters.empty()
                                         ? correctedValue(definition, needed)
                                         : correctedFunction(definition, needed, idle, _syntax.comments);
                          },
                      .who = std::format("'{}'", definition.name),
                      .place = {},
                      .range = binding.target->range,
                      .definition = id,
                      .missing = typedtree::shortest(missing) | ownDiverge });
        }

        /// @return What a `let f = fun …` has to say in its type. Only a person writes that.
        [[nodiscard]] CorrectedUses correctedValue(EffectDefinition const& definition, EffectSet needed) const
        {
            auto const type = _file.typeOf.find(definition.binding->target->id);
            auto const text =
                type == _file.typeOf.end() ? std::string { "…" } : typeWith(_file, type->second, needed);
            return { .text = std::format("let {}: {}", definition.name, text), .fix = {} };
        }

        void checkTopLevel()
        {
            auto const& main = _effects.main;
            if (_place == EffectPlace::Library || _file.resolved.kind == typedtree::FileKind::Module)
            {
                checkModuleCode(main);
                return;
            }
            if (_place == EffectPlace::TypedLine || _place == EffectPlace::SessionPart
                || (_syntax.uses && hasUnknownName(*_syntax.uses)))
                return;
            auto const* const repetition = repetitionIn(main);
            auto const isOwn =
                repetition != nullptr && ownerOf(repetition->range) == nullptr && !saysDiverge(_syntax.uses);
            auto const ownDiverge = isOwn ? EffectSet { Effect::Diverge } : EffectSet {};
            auto const missing = typedtree::shortest(missingIn(main, allowedBy(_syntax.uses))) | ownDiverge;
            auto const reasons = reasonsFor(main.causes, missing);
            auto const causeRange = reasons.empty() ? SourceRange {} : reasons.front().cause.range;
            declare(
                { .body = main,
                  .uses = _syntax.uses,
                  .idle = _idle,
                  .corrected = [this](EffectSet needed) { return correctedFile(_syntax, needed, _idle); },
                  .who = std::string { _file.resolved.kind == typedtree::FileKind::Session ? "this file"
                                                                                           : "this script" },
                  .place = " before the first statement",
                  .range = _syntax.uses ? _syntax.uses->range : causeRange,
                  .definition = std::nullopt,
                  .missing = missing });
        }

        void checkModuleCode(BodyEffects const& main)
        {
            auto const reasons = reasonsFor(main.causes, typedtree::shortest(missingIn(main, {})));
            if (reasons.empty())
                return;
            _found.push_back(
                { .diagnostic = { .severity = Severity::Error,
                                  .message = messageOf("the top-level code of a module must be pure, but it",
                                                       reasons.front()),
                                  .file = {},
                                  .range = reasons.front().cause.range,
                                  .hint = "move it into a function" },
                  .notes = notesFor(reasons, _effects, _places) });
        }

        /// Keeps a comparison until all of them are known, since the correction of one depends on the others.
        void declare(Declaration declaration)
        {
            if (declaration.definition && !declaration.missing.empty())
                _mistakes.emplace(*declaration.definition,
                                  Mistake { .missing = typedtree::withImplied(declaration.missing),
                                            .canWiden = canWiden(declaration.uses, _syntax.comments),
                                            .finding = {} });
            _declarations.push_back(std::move(declaration));
        }

        /// @return What a `uses` has to have after the correction. The mistake of another function counts
        ///         only if that one is corrected too: its `uses` may be right, and what it does wrong. Where
        ///         a loop or recursion is not shown to end, `diverge` is never added, since that would hide a
        ///         mistake for good. It only goes from a function that declares it to those that call it.
        [[nodiscard]] EffectSet neededBy(Declaration const& declaration)
        {
            auto const& body = declaration.body;
            auto const diverge = EffectSet { Effect::Diverge };
            // The one of its own is added below, if it has to be.
            auto needed =
                body.effects.own.contains(Effect::Diverge) ? body.complete - diverge : body.complete;
            // What may only have been meant is not asked for, see UnknownNames::AnyEffect.
            auto const isGuess = [&](Effect effect) {
                auto const mistake = mistakeIn(body, effect);
                auto const* const uses =
                    mistake ? &_definitions.at(*mistake)->binding->clauses.uses : nullptr;
                return isLoaded() && (uses == nullptr || (*uses && hasUnknownName(**uses)));
            };
            for (auto const& info: typedtree::EffectInfos)
                if (needed.contains(info.effect) && !body.effects.own.contains(info.effect)
                    && isGuess(info.effect))
                    needed = needed - EffectSet { info.effect };
            for (auto const& info: typedtree::EffectInfos)
                if (needed.contains(info.effect) && !body.effects.own.contains(info.effect))
                    if (auto const mistake = mistakeIn(body, info.effect);
                        mistake
                        && (!_mistakes.at(*mistake).canWiden
                            || (info.effect == Effect::Diverge && _endless.contains(*mistake))))
                        needed = needed - EffectSet { info.effect };
            auto const isOfOthers = body.effects.own.contains(Effect::Diverge)
                                    && !mayRepeatForever(declaration) && !mistakeIn(body, Effect::Diverge);
            // As long as anything may never end without saying so, a declaration can be about that.
            if (isOfOthers
                || (saysDiverge(declaration.uses)
                    && (body.effects.own.contains(Effect::Diverge) || !_endless.empty())))
                needed = needed | diverge;
            return needed;
        }

        /// @return Whether a loop or recursion in some code itself is not shown to end.
        [[nodiscard]] bool mayRepeatForever(Declaration const& declaration) const
        {
            return declaration.definition ? _endless.contains(*declaration.definition)
                                          : repetitionIn(declaration.body) != nullptr;
        }

        void report(Declaration const& declaration)
        {
            if (declaration.missing.empty())
            {
                if (declaration.uses && declaration.idle == IdleEffects::Removed)
                    reportIdle(declaration);
                return;
            }
            auto const reasons = reasonsFor(causesOf(declaration), declaration.missing);
            auto const severity = isLoaded() ? Severity::Warning : Severity::Error;
            // Only a person can say why something ends, or that it is meant not to.
            auto const isForPerson =
                declaration.missing == EffectSet { Effect::Diverge } && mayRepeatForever(declaration);
            auto fix =
                isForPerson ? std::vector<TextEdit> {} : declaration.corrected(neededBy(declaration)).fix;
            auto notes = notesFor(reasons, _effects, _places);
            auto const others =
                declaration.definition ? _others.find(*declaration.definition) : _others.end();
            auto const isCircle = others != _others.end() && !reasons.empty() && reasons.front().isEndless();
            if (others != _others.end())
                for (auto const other: others->second)
                {
                    auto const& each = *_definitions.at(other);
                    if (notes.size() < MostNotes)
                        notes.push_back(
                            noteAt(each.binding->target->range,
                                   std::format("'{}' calls itself through the others too", each.name)));
                }
            if (declaration.definition)
                _mistakes.at(*declaration.definition).finding = _found.size();
            auto const message = [&] {
                if (isCircle)
                    return circleMessage(declaration.who, namesOf(others->second));
                if (reasons.empty())
                    return std::format(
                        "{} uses {}, but does not say so", declaration.who, inWords(declaration.missing));
                return messageOf(declaration.who, reasons.front());
            };
            _found.push_back({ .diagnostic = { .severity = severity,
                                               .message = message(),
                                               .file = {},
                                               .range = declaration.range,
                                               .hint = hintFor(declaration, reasons),
                                               .fix = std::move(fix) },
                               .notes = std::move(notes) });
        }

        /// @return Why some code has its effects. Of a loop in it, that is the loop, also if another function
        ///         runs it.
        [[nodiscard]] std::vector<EffectCause> causesOf(Declaration const& declaration) const
        {
            auto causes = declaration.body.causes;
            auto const repetition =
                declaration.definition ? _repetitions.find(*declaration.definition) : _repetitions.end();
            if (repetition == _repetitions.end())
                return causes;
            std::erase_if(causes, [](EffectCause const& each) { return each.effect == Effect::Diverge; });
            causes.push_back(repetition->second);
            std::ranges::stable_sort(causes, {}, &EffectCause::range);
            return causes;
        }

        [[nodiscard]] std::vector<std::string> namesOf(std::span<syntax::NodeId const> definitions) const
        {
            return definitions | std::views::transform([&](syntax::NodeId each) {
                       return std::string { _places.nameOf(each) };
                   })
                   | std::ranges::to<std::vector>();
        }

        /// @param uses A text that ends with a `uses` without `diverge`.
        /// @return It with the word, also if another effect implies it.
        [[nodiscard]] static std::string withDiverge(std::string uses)
        {
            constexpr auto None = std::string_view { "none" };
            if (!uses.ends_with(None))
                return uses + ", diverge";
            uses.resize(uses.size() - None.size());
            return uses + "diverge";
        }

        [[nodiscard]] std::string hintFor(Declaration const& declaration,
                                          std::vector<EffectReason> const& reasons)
        {
            // What only another declaration claims is left out if there is more to say, as in the fix.
            auto const diverge = EffectSet { Effect::Diverge };
            auto const corrected = neededBy(declaration);
            auto const others = declaration.missing - diverge;
            auto const isInFix = others.empty() || !(others - (others - corrected)).empty();
            auto const needed = isInFix ? corrected : corrected | others;
            auto const endless = std::ranges::find_if(reasons, &EffectReason::isEndless);
            if (endless == reasons.end())
                return std::format("write{}: {}",
                                   declaration.uses ? std::string_view {} : declaration.place,
                                   declaration.corrected(needed).text);
            auto const measure = measureAt(endless->cause.range);
            auto const otherwise = withDiverge(declaration.corrected(needed - diverge).text);
            if (reasons.size() > 1)
                return measure.empty() ? std::format("write: {}", otherwise)
                                       : std::format("write: {}, and: decreases {}",
                                                     declaration.corrected(needed).text,
                                                     measure);
            if (!measure.empty())
                return std::format("write: decreases {}, or: {}", measure, otherwise);
            return std::format("write 'decreases …' {}, or: {}",
                               endless->cause.kind == CauseKind::Loop ? "at the start of its body"
                                                                      : "with what gets smaller",
                               otherwise);
        }

        /// @param range The place of an EndingOf.
        /// @return Its measure; empty if it has none.
        [[nodiscard]] std::string measureAt(SourceRange const& range) const
        {
            for (auto const* const all: { &_endings.functions, &_endings.loops })
                for (auto const& ending: *all | std::views::values)
                    if (ending.range == range && !ending.measure.empty())
                        return ending.measure;
            return {};
        }

        /// Warns about effects that are declared, but not used.
        void reportIdle(Declaration const& declaration)
        {
            auto const needed = neededBy(declaration);
            auto const useful = typedtree::withImplied(needed | declaration.body.effects.own);
            auto idle = EffectSet {};
            auto range = std::optional<SourceRange> {};
            for (auto const& each: declaration.uses->effects)
                if (auto const effect = typedtree::effectNamed(each.name);
                    effect && !useful.contains(*effect))
                {
                    idle = idle | EffectSet { *effect };
                    range = range.value_or(each.range);
                }
            if (!range)
                return;
            auto const names = inWords(idle);
            auto const isOne = !names.contains(' ');
            auto corrected = declaration.corrected(needed);
            _found.push_back(
                { .diagnostic = { .severity = Severity::Warning,
                                  .message = std::format("{} {} declared, but nothing here uses {}",
                                                         names,
                                                         isOne ? "is" : "are",
                                                         isOne ? "it" : "them"),
                                  .file = {},
                                  .range = *range,
                                  .hint = std::format("write: {}", corrected.text),
                                  .fix = std::move(corrected.fix) },
                  .notes = {} });
        }

        /// Lets the fix of each mistake also correct those that have to declare more because of it, so that
        /// few passes are enough, however long the way is. One pass is not always: what a person has written
        /// in a type can ask its users for more afterwards.
        void correctCallers()
        {
            for (auto const& declaration: _declarations)
            {
                auto const needed = neededBy(declaration);
                auto const later = needed - allowedBy(declaration.uses);
                if (!declaration.missing.empty() || later.empty())
                    continue;
                auto const fix = declaration.corrected(needed).fix;
                auto mistakes = std::unordered_set<syntax::NodeId> {};
                for (auto const& info: typedtree::EffectInfos)
                    if (later.contains(info.effect))
                        if (auto const mistake = mistakeFor(declaration, info.effect))
                            mistakes.insert(*mistake);
                for (auto const mistake: mistakes)
                    if (auto const finding = _mistakes.at(mistake).finding)
                        if (auto& known = _found[*finding].diagnostic.fix; !known.empty())
                            known.append_range(fix);
            }
        }

        /// @return The function that is reported because of an effect that some code will have to declare.
        [[nodiscard]] std::optional<syntax::NodeId> mistakeFor(Declaration const& declaration, Effect effect)
        {
            // It can be one of a circle itself.
            if (declaration.definition && effect == Effect::Diverge)
                if (auto const endless = _endless.find(*declaration.definition); endless != _endless.end())
                    return endless->second;
            return mistakeIn(declaration.body, effect);
        }

        // }}}
        // {{{ What is not known

        /// Something that is used has no known effects. It counts as if it could do anything, but no `uses`
        /// can be right about it. What the prompt runs needs none.
        void checkNotKnown()
        {
            if (_place == EffectPlace::TypedLine || isLoaded())
                return;
            for (auto const& range: _effects.notKnown)
                _found.push_back(
                    { .diagnostic = { .severity = Severity::Error,
                                      .message = "the effects of what is used here are not known",
                                      .file = {},
                                      .range = range,
                                      .hint = {} },
                      .notes = {} });
        }

        // }}}
        // {{{ Values

        /// @return The effects of the functions that an exported value holds, and its whole type; nothing if
        /// they have none.
        [[nodiscard]] std::optional<std::pair<EffectSet, std::string>> heldBy(syntax::NodeId pattern,
                                                                              std::string const& path) const
        {
            auto const type = _file.exports.find(path);
            auto const effects = _effects.definitions.find(pattern);
            if (type == _file.exports.end() || effects == _effects.definitions.end())
                return std::nullopt;
            auto const& scheme = type->second;
            auto const& arrows = effects->second.arrows;
            auto held = EffectSet {};
            for (auto const index: GivenArrows { scheme.types }.of(scheme.type))
                if (index < arrows.size())
                    held = held | arrows[index].own;
            if (held.empty())
                return std::nullopt;
            auto const plain = Scheme { .types = scheme.types, .type = scheme.type, .variables = {} };
            return std::pair { held, toString(plain, effects->second) };
        }

        [[nodiscard]] static std::string holdsMessage(std::string_view name, EffectSet held)
        {
            return std::format("'{}' holds functions that use {}, but its type does not say so",
                               name,
                               inWords(typedtree::shortest(held)));
        }

        void checkValue(EffectDefinition const& definition)
        {
            auto const& binding = *definition.binding;
            if (definition.reach != Reach::Exported || binding.type)
                return;
            auto const held = heldBy(binding.target->id, definition.path);
            if (!held)
                return;
            _found.push_back(
                { .diagnostic = { .severity = Severity::Error,
                                  .message = holdsMessage(definition.name, held->first),
                                  .file = {},
                                  .range = binding.target->range,
                                  .hint = std::format("write let {}: {}", definition.name, held->second),
                                  .fix = { insertedBehind(binding.target->range, ": " + held->second) } },
                  .notes = {} });
        }

        void checkPart(ExportedPart const& part)
        {
            if (auto const held = heldBy(part.pattern, part.path))
                _found.push_back(
                    { .diagnostic = { .severity = Severity::Error,
                                      .message = holdsMessage(part.name, held->first),
                                      .file = {},
                                      .range = part.range,
                                      .hint = std::format("write a 'let' of its own for it: 'let {}: {}'",
                                                          part.name,
                                                          held->second) },
                      .notes = {} });
        }

        // }}}
        // {{{ Functions where their effects are not allowed

        [[nodiscard]] static EffectSet tooMuchIn(EffectMismatch const& mismatch)
        {
            return typedtree::shortest(mismatch.given - typedtree::withImplied(mismatch.allowed));
        }

        /// Nothing here has a fix. The type is a promise that somebody has written, and it can just as well
        /// be the function that is wrong.
        void checkMismatches()
        {
            for (auto const& each: _effects.mismatches)
            {
                auto const* const written = each.written ? _places.functionTypeAt(*each.written) : nullptr;
                // What stands there instead of a wrong name is not known, so that error is enough.
                if (written != nullptr && written->type->uses && hasUnknownName(*written->type->uses))
                    continue;
                _found.push_back(
                    { .diagnostic = { .severity = Severity::Error,
                                      .message = messageFor(each),
                                      .file = {},
                                      .range = each.range,
                                      .hint = each.helper.empty()
                                                  ? hintFor(each, written)
                                                  : std::format("move '{}' to the top level", each.helper) },
                      .notes = {} });
            }
        }

        /// @return Whether a name is that of a case or type, and not that of a function or field.
        [[nodiscard]] static bool isCapitalized(std::string_view name)
        {
            return !name.empty() && name.front() >= 'A' && name.front() <= 'Z';
        }

        /// @return What a function is given to and what that allows, behind a `but`.
        [[nodiscard]] static std::string takerOf(EffectMismatch const& mismatch)
        {
            using Kind = EffectMismatch::Kind;
            auto const& allowed = mismatch.allowed;
            if (mismatch.kind == Kind::Written)
                return allowed.empty()
                           ? std::string { "its written type allows no effects" }
                           : std::format("its written type says that it uses only {}", inWords(allowed));
            auto const name = std::format("'{}'", mismatch.taker);
            auto const isFunction = mismatch.kind == Kind::Argument && !isCapitalized(mismatch.taker);
            if (isFunction && !mismatch.taker.empty())
                return allowed.empty()
                           ? std::format("{} accepts only functions without effects here", name)
                           : std::format("{} takes one that uses only {}", name, inWords(allowed));
            auto place = std::string { "the type of its place" };
            if (!mismatch.taker.empty())
                place = (isCapitalized(mismatch.taker) ? "the type of " : "the type of the field ") + name;
            return std::format(
                "{} allows {}", place, allowed.empty() ? "no effects" : "only " + inWords(allowed));
        }

        /// @return Which code has to be pure, if no function is given.
        [[nodiscard]] static std::string_view wordFor(EffectMismatch::Kind kind)
        {
            using Kind = EffectMismatch::Kind;
            switch (kind)
            {
                case Kind::Lazy: return "a 'lazy'";
                case Kind::Seq: return "a 'seq'";
                case Kind::Condition: return "a condition";
                default: return {};
            }
        }

        /// @return The same, behind `before the`.
        [[nodiscard]] static std::string_view wordInHint(EffectMismatch::Kind kind)
        {
            auto word = wordFor(kind);
            word.remove_prefix(std::string_view { "a " }.size());
            return word;
        }

        /// @param mismatch One whose kind is Kept.
        [[nodiscard]] static std::string messageForKept(EffectMismatch const& mismatch)
        {
            using Reason = EffectMismatch::Reason;
            auto const& taker = mismatch.taker;
            switch (mismatch.reason)
            {
                case Reason::Parameter:
                    return std::format("'{}' keeps '{}', whose effects are not known", taker, mismatch.what);
                case Reason::TooLarge:
                    return std::format(
                        "'{}' keeps this, but its type is too large to look through, so it may "
                        "hold a ref",
                        taker);
                case Reason::Ref: return std::format("'{}' keeps this, so it cannot hold a ref", taker);
                case Reason::Effects:
                case Reason::Kept:
                case Reason::Holder: break;
            }
            return std::format("'{}' keeps this, so it cannot be a function that uses state", taker);
        }

        /// @param mismatch One whose kind is Thread.
        [[nodiscard]] static std::string messageForThread(EffectMismatch const& mismatch)
        {
            using Reason = EffectMismatch::Reason;
            if (mismatch.reason == Reason::Ref)
                return std::format("'{}' runs this on other threads, so it cannot use the ref '{}'",
                                   mismatch.taker,
                                   mismatch.what);
            if (mismatch.reason == Reason::Effects)
                return std::format("'{}' runs this on other threads, so it cannot use state", mismatch.taker);
            return std::format("'{}' runs this on other threads, but the effects of '{}' are not known",
                               mismatch.taker,
                               mismatch.what);
        }

        /// @param mismatch One whose kind is Lock.
        [[nodiscard]] static std::string messageForLock(EffectMismatch const& mismatch)
        {
            if (mismatch.reason != EffectMismatch::Reason::Effects)
                return std::format(
                    "'{}' runs this while it holds the lock, but the effects of '{}' are not known",
                    mismatch.taker,
                    mismatch.what);
            auto const tooMuch = tooMuchIn(mismatch);
            if (tooMuch.contains(Effect::Threads))
                return std::format("'{}' runs this while it holds the lock, so it cannot use threads, which "
                                   "could wait for it",
                                   mismatch.taker);
            if (tooMuch.contains(Effect::Shared))
                return std::format(
                    "'{}' runs this while it holds the lock with level {}, so it cannot take one with "
                    "level {}",
                    mismatch.taker,
                    mismatch.allowed.lowestLock().value_or(0) - 1,
                    tooMuch.lowestLock().value_or(0));
            return std::format("'{}' runs this while it holds the lock, so it must end, but it uses {}",
                               mismatch.taker,
                               inWords(tooMuch));
        }

        [[nodiscard]] std::string messageFor(EffectMismatch const& mismatch) const
        {
            using Kind = EffectMismatch::Kind;
            using Reason = EffectMismatch::Reason;
            if (mismatch.kind == Kind::TooLarge)
                return "the type of this is too large, so nothing is known about the functions in it";
            if (mismatch.kind == Kind::Text)
                return mismatch.reason == Reason::TooLarge
                           ? std::format(
                                 "'{}' makes a text of this, but its type is too large to look through, so "
                                 "it may hold a ref",
                                 mismatch.taker)
                           : std::format("'{}' makes a text of this, so it cannot hold a ref",
                                         mismatch.taker);
            if (mismatch.kind == Kind::Kept)
                return messageForKept(mismatch);
            if (mismatch.kind == Kind::Thread)
                return messageForThread(mismatch);
            if (mismatch.kind == Kind::Lock)
                return messageForLock(mismatch);
            auto const tooMuch = tooMuchIn(mismatch);
            if (auto const word = wordFor(mismatch.kind); !word.empty())
            {
                if (mismatch.reason == Reason::Ref)
                    return std::format("{} has to be pure, but this uses the ref '{}'", word, mismatch.what);
                if (mismatch.reason == Reason::Holder)
                    return std::format(
                        "{} has to be pure, but this keeps '{}', which holds a ref", word, mismatch.what);
                if (mismatch.reason == Reason::Kept)
                    return std::format("{} has to be pure, but this keeps '{}', whose effects are not known",
                                       word,
                                       mismatch.what);
                if (mismatch.reason == Reason::Parameter)
                    return std::format("{} has to be pure, but this calls '{}', whose effects are not known",
                                       word,
                                       mismatch.what);
                return tooMuch == EffectSet { Effect::Diverge }
                           ? std::format("{} has to end, but this may never finish", word)
                           : std::format("{} has to be pure, but this uses {}", word, inWords(tooMuch));
            }
            if (mismatch.kind == Kind::Written && mismatch.reason != Reason::Effects
                && !mismatch.taker.empty())
                return std::format("'{0}' gives out a function that uses '{1}', so the type of '{1}' has to "
                                   "state its effects",
                                   mismatch.taker,
                                   mismatch.what);
            auto const name = _places.nameAt(mismatch.range);
            auto const who = name.empty() ? std::string { "this function" } : std::format("'{}'", name);
            auto const what = [&] {
                if (mismatch.reason != Reason::Effects)
                    return std::format("the effects of '{}' are not known", mismatch.what);
                if (tooMuch == EffectSet { Effect::Diverge })
                    return std::format("{} may never finish", who);
                return std::format("{} uses {}", who, inWords(tooMuch));
            };
            return std::format("{}, but {}", what(), takerOf(mismatch));
        }

        /// @param written The type that would have to change; null if it is not in this file.
        [[nodiscard]] std::string hintFor(EffectMismatch const& mismatch,
                                          WrittenFunctionType const* written) const
        {
            using Kind = EffectMismatch::Kind;
            using Reason = EffectMismatch::Reason;
            if (mismatch.kind == Kind::TooLarge)
                return "write a type with a name of its own for its parts";
            if (mismatch.kind == Kind::Lock)
                return tooMuchIn(mismatch).contains(Effect::Shared)
                           ? "give the lock that is taken second a higher level: Lock.at 10 …"
                           : "do that before or after the lock is held";
            if (mismatch.kind == Kind::Thread)
                return "give out a result instead, and put the results together afterwards";
            if (mismatch.kind == Kind::Text
                || (mismatch.kind == Kind::Kept && mismatch.reason == Reason::Ref))
                return mismatch.what.empty() ? std::string {}
                                             : std::format("give it the content: {}.value", mismatch.what);
            if (mismatch.kind == Kind::Kept && mismatch.reason != Reason::Parameter)
                return {};
            if (mismatch.reason == Reason::Ref)
                return std::format("read its value before the {}", wordInHint(mismatch.kind));
            if (mismatch.reason == Reason::Holder)
                return std::format("take what is needed out of it before the {}", wordInHint(mismatch.kind));
            if (mismatch.reason == Reason::Parameter || mismatch.reason == Reason::Kept)
                return hintForParameter(mismatch);
            if (mismatch.kind == Kind::Lazy)
                return "make it a function: fun () -> …";
            if (mismatch.kind == Kind::Seq)
                return "read what is needed before the 'seq'";
            if (mismatch.kind == Kind::Condition)
                return "a condition can only compute something from values that are there already";
            auto const tooMuch = tooMuchIn(mismatch);
            if (written == nullptr)
                return hintForUnwritten(mismatch);
            auto const type = textOf(*written->type, typedtree::shortest(mismatch.allowed | tooMuch));
            if (mismatch.kind == Kind::Written && type)
                return std::format("write: {}", *type);
            if (!written->field.empty() && type)
                return std::format("write in the type: {}: {}", written->field, *type);
            auto const added = inWords(tooMuch);
            if (mismatch.kind == Kind::Argument && !isCapitalized(mismatch.taker))
                return std::format("add {} to the type of the parameter", added);
            return mismatch.taker.empty() ? std::format("add {} to the type", added)
                                          : std::format("add {} to the type of '{}'", added, mismatch.taker);
        }

        /// @return `(f: unit -> unit uses net)`; nothing if its type is not known.
        [[nodiscard]] std::optional<std::string> parameterWith(EffectParameter const& parameter,
                                                               EffectSet effects) const
        {
            auto const type = _file.typeOf.find(parameter.pattern);
            if (type == _file.typeOf.end() || countArrows(_file.types, type->second) == 0)
                return std::nullopt;
            return std::format("({}: {})", parameter.name, typeWith(_file, type->second, effects));
        }

        /// The effects of a parameter are not known: its type has to state them.
        [[nodiscard]] std::string hintForParameter(EffectMismatch const& mismatch) const
        {
            auto const* const parameter = _places.parameterAt(mismatch.what, mismatch.range);
            // A `seq` may never end, but nobody has to say that of the parameter.
            // What is kept may do much, but the simplest is to do nothing.
            auto const isShorter =
                mismatch.kind == EffectMismatch::Kind::Seq || mismatch.kind == EffectMismatch::Kind::Kept;
            auto const allowed = isShorter ? EffectSet {} : mismatch.allowed;
            auto const text = parameter == nullptr ? std::nullopt : parameterWith(*parameter, allowed);
            if (!text)
                return {};
            if (mismatch.kind == EffectMismatch::Kind::Argument && parameter->type == nullptr)
                return std::format("write the type of the parameter: {}", *text);
            auto const whole = mismatch.kind == EffectMismatch::Kind::Written
                                   ? withLastArguments(mismatch.taker)
                                   : std::string {};
            return whole.empty() ? std::format("write {}", *text)
                                 : std::format("write {}, or take the last argument too: {}", *text, whole);
        }

        /// @return `let compose f g x = …` for a function that gives out a `fun x -> …`; else nothing.
        [[nodiscard]] std::string withLastArguments(std::string_view name) const
        {
            auto const definitions = _places.definitions();
            auto const definition = std::ranges::find(definitions, name, &EffectDefinition::name);
            if (definition == definitions.end())
                return {};
            auto const* const lambda = std::get_if<syntax::Lambda>(&definition->binding->body->node);
            if (lambda == nullptr)
                return {};
            auto text = std::format("let {}", name);
            for (auto const* const parameters: { &definition->binding->parameters, &lambda->parameters })
                for (auto const& parameter: *parameters)
                {
                    auto const* const each = std::get_if<syntax::NamePattern>(&parameter.pattern->node);
                    text += each == nullptr ? " _" : " " + each->name;
                }
            return text + " = …";
        }

        /// A function is given to a parameter without a written type.
        [[nodiscard]] std::string hintForUnwritten(EffectMismatch const& mismatch) const
        {
            auto const definitions = _places.definitions();
            auto const taker = std::ranges::find(definitions, mismatch.taker, &EffectDefinition::name);
            if (taker == definitions.end())
                return {};
            for (auto const& parameter: _places.parameters())
                if (parameter.type == nullptr && isWithin(parameter.scope, taker->binding->range))
                    if (auto const text = parameterWith(
                            parameter, typedtree::shortest(mismatch.allowed | tooMuchIn(mismatch))))
                        return std::format("write the type of the parameter: {}", *text);
            return {};
        }

        [[nodiscard]] static bool isWithin(SourceRange const& range, SourceRange const& whole)
        {
            return std::pair { whole.line, whole.column } <= std::pair { range.line, range.column }
                   && std::pair { range.endLine, range.endColumn }
                          <= std::pair { whole.endLine, whole.endColumn };
        }

        // }}}

        TypedFile const& _file;
        syntax::File const& _syntax;
        EffectsOfFile const& _effects;
        Endings const& _endings;
        EffectPlace _place {};
        ImportedModules _modules {};
        EffectPlaces _places;
        Reports& _reports;
        std::vector<Finding> _found;
        std::vector<Declaration> _declarations;                   ///< All that was compared.
        IdleEffects _idle { IdleEffects::Kept };                  ///< See findOut().
        std::map<EffectOf, std::optional<syntax::NodeId>> _known; ///< What mistakeBehind() found.
        std::unordered_map<syntax::NodeId, EffectDefinition const*> _definitions;
        std::unordered_map<syntax::NodeId, EffectSet> _declared; ///< By the functions that have a `uses`.
        std::unordered_map<syntax::NodeId, Mistake> _mistakes;   ///< By the functions.
        /// The functions that may never end and do not say so, each with the one where that is reported.
        std::unordered_map<syntax::NodeId, syntax::NodeId> _endless;
        std::unordered_map<syntax::NodeId, EffectCause> _repetitions;            ///< Why these may never end.
        std::map<SourcePosition, EffectDefinition const*> _byStart;              ///< All functions.
        std::unordered_map<syntax::NodeId, std::vector<syntax::NodeId>> _others; ///< The rest of a circle.
    };
} // namespace

void checkEffects(RuleInput const& input,
                  EffectsOfFile const& effects,
                  Endings const& endings,
                  EffectPlace place,
                  ImportedModules modules,
                  Reports& reports)
{
    EffectRules { input, effects, endings, place, modules, reports }.run();
}

void checkTopLevelEffects(RuleInput const& input,
                          EffectsOfFile const& effects,
                          Endings const& endings,
                          EffectPlace place,
                          ImportedModules modules,
                          Reports& reports)
{
    EffectRules { input, effects, endings, place, modules, reports }.runTopLevel();
}

void checkEffectNames(syntax::File const& file, typedtree::FileKind kind, Reports& reports)
{
    auto const places = EffectPlaces { file, kind };
    for (auto const* const list: places.lists())
        for (auto const& each: list->effects)
            if (!typedtree::effectNamed(each.name))
                reports.add(unknownEffect(each, Severity::Error), {});
}

} // namespace endo::frontend
