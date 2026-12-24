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

    constexpr auto TopLevelCode = std::string_view { "the top-level code" };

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

    /// Checks one file.
    class EffectRules
    {
      public:
        /// @param reports Receives what is found. All parameters must outlive this object.
        EffectRules(RuleInput const& input,
                    EffectsOfFile const& effects,
                    Endings const& endings,
                    EffectPlace place,
                    Reports& reports):
            _file { input.file },
            _syntax { input.file.resolved.file },
            _effects { effects },
            _endings { endings },
            _place { place },
            _places { _syntax, input.file.resolved.kind },
            _reports { reports }
        {
        }

        void run() &&
        {
            if (_syntax.uses)
                checkNames(*_syntax.uses);
            for (auto const* const list: _places.lists())
                checkNames(*list);
            for (auto const& definition: _places.definitions())
            {
                if (definition.binding->parameters.empty())
                    checkValue(definition);
                if (auto const body = bodyToCheck(definition))
                    checkFunction(definition, *body);
            }
            for (auto const& part: _places.parts())
                checkPart(part);
            checkTopLevel();
            checkMismatches();
            checkNotKnown();
            correctCallers();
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

        /// Something that says enough as long as what it uses says too little.
        struct Caller
        {
            BodyEffects const* body {}; ///< What it does.
            EffectSet missing;          ///< What it will have to declare as well.
            std::vector<TextEdit> fix;  ///< How it does.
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
        };

        // {{{ Names

        void checkNames(syntax::EffectList const& list)
        {
            for (auto const& each: list.effects)
                if (!typedtree::effectNamed(each.name))
                    _found.push_back(
                        { .diagnostic = { .severity = Severity::Error,
                                          .message = std::format("unknown effect '{}'", each.name),
                                          .file = {},
                                          .range = each.range,
                                          .hint = hintForName(each.name) },
                          .notes = {} });
        }

        [[nodiscard]] static std::string hintForName(std::string const& name)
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
            return closest.best().empty() ? std::string {}
                                          : std::format("did you mean '{}'?", closest.best());
        }

        // }}}
        // {{{ Functions and the top-level code

        /// @return What a function does, if it has to be compared with what it declares.
        [[nodiscard]] BodyEffects const* findBody(EffectDefinition const& definition) const
        {
            auto const body = _effects.bodies.find(definition.binding->target->id);
            return body == _effects.bodies.end() ? nullptr : &body->second;
        }

        [[nodiscard]] std::optional<BodyEffects const*> bodyToCheck(EffectDefinition const& definition) const
        {
            auto const& binding = *definition.binding;
            auto const mustDeclare = definition.reach == Reach::Exported && !binding.parameters.empty();
            auto const* const body = findBody(definition);
            return body != nullptr && (binding.clauses.uses || mustDeclare) ? std::optional { body }
                                                                            : std::nullopt;
        }

        /// @return Whether nobody but the code itself can say that it ends, and its text shows how.
        [[nodiscard]] static bool isOwnEnding(BodyEffects const& body)
        {
            auto const cause = std::ranges::find(body.causes, Effect::Diverge, &EffectCause::effect);
            return cause != body.causes.end() && !cause->through
                   && EffectReason { .effects = {}, .cause = *cause }.isEndless();
        }

        /// @return What is done and not declared. Something whose recursion could have a `decreases` is
        ///         reported there, and not at its callers.
        [[nodiscard]] static EffectSet missingIn(BodyEffects const& body, EffectSet allowed)
        {
            auto missing = body.effects.own - allowed;
            if (!body.complete.contains(Effect::Diverge) && !isOwnEnding(body))
                missing = missing - EffectSet { Effect::Diverge };
            return typedtree::shortest(missing);
        }

        /// @return The effects that a `uses` has to have, without what a `decreases` can make unnecessary.
        [[nodiscard]] static EffectSet neededBy(BodyEffects const& body)
        {
            auto const own = body.complete.contains(Effect::Diverge)
                                 ? body.effects.own
                                 : body.effects.own - EffectSet { Effect::Diverge };
            return own | body.complete;
        }

        void checkFunction(EffectDefinition const& definition, BodyEffects const* body)
        {
            auto const& binding = *definition.binding;
            auto const idle = definition.reach == Reach::Exported ? IdleEffects::Kept : IdleEffects::Removed;
            compare({ .body = *body,
                      .uses = binding.clauses.uses,
                      .idle = idle,
                      .corrected =
                          [&, idle](EffectSet needed) {
                              return correctedFunction(definition, needed, idle, _syntax.comments);
                          },
                      .who = std::format("'{}'", definition.name),
                      .place = {} },
                    binding.target->range,
                    binding.target->id);
            checkParameters(definition, *body);
        }

        /// The type of a function has to say whose effects are added to its own.
        void checkParameters(EffectDefinition const& definition, BodyEffects const& body)
        {
            auto const& parameters = definition.binding->parameters;
            auto const types =
                parameters
                | std::views::transform(
                    [](syntax::Parameter const& each) -> syntax::TypeExpr const* { return each.type.get(); })
                | std::ranges::to<std::vector>();
            if (types.empty())
                return;
            auto const lastArrow = effectsAtLast(types);
            for (auto const number: body.effects.ofParameters)
            {
                if (number < types.size()
                    && (types[number] == nullptr || std::ranges::contains(lastArrow.ofParameters, number)))
                    continue;
                auto const* const name =
                    number < types.size()
                        ? std::get_if<syntax::NamePattern>(&parameters[number].pattern->node)
                        : nullptr;
                _found.push_back(
                    { .diagnostic = { .severity = Severity::Error,
                                      .message = std::format(
                                          "'{}' calls {}, whose effects its type does not state",
                                          definition.name,
                                          name == nullptr ? "a parameter" : std::format("'{}'", name->name)),
                                      .file = {},
                                      .range = definition.binding->target->range,
                                      .hint = {} },
                      .notes = {} });
                return;
            }
        }

        /// @return What the last arrow of a function has by its head.
        [[nodiscard]] static LatentEffects effectsAtLast(std::span<syntax::TypeExpr const* const> parameters)
        {
            auto const arrows = effectsOfHead(parameters, nullptr, std::nullopt).arrows;
            auto last = LatentEffects {};
            // Only that arrow can have the numbers of all parameters.
            for (auto const& arrow: arrows)
                if (arrow.ofParameters.size() > last.ofParameters.size())
                    last = arrow;
            return last;
        }

        void checkTopLevel()
        {
            auto const& main = _effects.main;
            if (_place == EffectPlace::Library || _file.resolved.kind == typedtree::FileKind::Module)
            {
                checkModuleCode(main);
                return;
            }
            if (_place == EffectPlace::TypedLine)
                return;
            auto const missing = reasonsFor(main.causes, missingIn(main, allowedBy(_syntax.uses)));
            auto const range = _syntax.uses      ? _syntax.uses->range
                               : missing.empty() ? SourceRange {}
                                                 : missing.front().cause.range;
            compare({ .body = main,
                      .uses = _syntax.uses,
                      .idle = IdleEffects::Removed,
                      .corrected = [&](EffectSet needed) { return correctedFile(_syntax, needed); },
                      .who = std::string { TopLevelCode },
                      .place = " before the first statement" },
                    range,
                    std::nullopt);
        }

        void checkModuleCode(BodyEffects const& main)
        {
            if (_syntax.uses)
                reportIdle({ .body = main,
                             .uses = _syntax.uses,
                             .idle = IdleEffects::Removed,
                             .corrected = [&](EffectSet needed) { return correctedFile(_syntax, needed); },
                             .who = std::string { TopLevelCode },
                             .place = {} });
            auto const reasons = reasonsFor(main.causes, missingIn(main, {}));
            if (reasons.empty())
                return;
            auto const who = std::format("{} of a module must be pure, but it", TopLevelCode);
            _found.push_back({ .diagnostic = { .severity = Severity::Error,
                                               .message = messageOf(who, reasons.front()),
                                               .file = {},
                                               .range = reasons.front().cause.range,
                                               .hint = "move it into a function" },
                               .notes = notesFor(reasons, _effects, _places) });
        }

        /// Compares what some code does with what it declares.
        /// @param range Where to report it.
        /// @param definition The function; nothing for the top-level code.
        void compare(Declaration const& declaration,
                     SourceRange const& range,
                     std::optional<syntax::NodeId> definition)
        {
            auto const& body = declaration.body;
            auto const allowed = allowedBy(declaration.uses);
            auto const missing = missingIn(body, allowed);
            auto fix = declaration.corrected(body.complete).fix;
            if (missing.empty())
            {
                if (declaration.uses && declaration.idle == IdleEffects::Removed)
                    reportIdle(declaration);
                if (auto const later = body.complete - allowed; !later.empty())
                    _callers.push_back({ .body = &body, .missing = later, .fix = std::move(fix) });
                return;
            }
            auto const reasons = reasonsFor(body.causes, missing);
            auto const severity = _place == EffectPlace::LoadedSession ? Severity::Warning : Severity::Error;
            if (definition)
                _reported.emplace(*definition, _found.size());
            _found.push_back(
                { .diagnostic = { .severity = severity,
                                  .message = reasons.empty() ? std::format("{} uses {}, but does not say so",
                                                                           declaration.who,
                                                                           inWords(missing))
                                                             : messageOf(declaration.who, reasons.front()),
                                  .file = {},
                                  .range = range,
                                  .hint = hintFor(declaration, reasons),
                                  .fix = std::move(fix) },
                  .notes = notesFor(reasons, _effects, _places) });
        }

        [[nodiscard]] std::string hintFor(Declaration const& declaration,
                                          std::vector<EffectReason> const& reasons) const
        {
            auto const needed = neededBy(declaration.body);
            auto const text = declaration.corrected(needed).text;
            auto const endless = std::ranges::find_if(reasons, &EffectReason::isEndless);
            if (endless == reasons.end())
                return std::format(
                    "write{}: {}", declaration.uses ? std::string_view {} : declaration.place, text);
            auto const measure = measureAt(endless->cause.range);
            if (reasons.size() > 1)
                return measure.empty() ? std::format("write: {}", text)
                                       : std::format("write: {}, and: decreases {}", text, measure);
            auto const otherwise = declaration.corrected(needed | EffectSet { Effect::Diverge }).text;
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
            auto const needed = neededBy(declaration.body);
            auto const useful = typedtree::withImplied(needed);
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
            _found.push_back(
                { .diagnostic = { .severity = Severity::Warning,
                                  .message = std::format("{} {} declared, but nothing here uses {}",
                                                         names,
                                                         isOne ? "is" : "are",
                                                         isOne ? "it" : "them"),
                                  .file = {},
                                  .range = *range,
                                  .hint = std::format("write: {}", declaration.corrected(needed).text),
                                  .fix = declaration.corrected(declaration.body.complete).fix },
                  .notes = {} });
        }

        /// Lets the fix of each mistake also correct those that have to declare more because of it, so that
        /// one pass is enough.
        void correctCallers()
        {
            for (auto const& caller: _callers)
            {
                auto mistakes = std::unordered_set<std::size_t> {};
                for (auto const& info: typedtree::EffectInfos)
                    if (caller.missing.contains(info.effect))
                        if (auto const mistake = mistakeBehind(*caller.body, info.effect))
                            mistakes.insert(*mistake);
                for (auto const mistake: mistakes)
                    _found[mistake].diagnostic.fix.append_range(caller.fix);
            }
        }

        /// @return Which finding is about the function that brings an effect without saying so.
        [[nodiscard]] std::optional<std::size_t> mistakeBehind(BodyEffects const& body, Effect effect) const
        {
            auto seen = std::unordered_set<syntax::NodeId> {};
            auto const* next = &body;
            while (next != nullptr)
            {
                auto const cause = std::ranges::find(next->causes, effect, &EffectCause::effect);
                if (cause == next->causes.end() || !cause->through || !seen.insert(*cause->through).second)
                    return std::nullopt;
                if (auto const found = _reported.find(*cause->through); found != _reported.end())
                    return found->second;
                auto const behind = _effects.bodies.find(*cause->through);
                next = behind == _effects.bodies.end() ? nullptr : &behind->second;
            }
            return std::nullopt;
        }

        // }}}
        // {{{ What is not known

        /// Something that is used has no known effects. It counts as if it could do anything, but no `uses`
        /// can be right about it.
        void checkNotKnown()
        {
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

        void checkMismatches()
        {
            // Two functions at one place are one change of its type.
            auto needed = std::map<SourceRange, EffectSet> {};
            for (auto const& each: _effects.mismatches)
                if (each.written)
                    needed[*each.written] = needed[*each.written] | tooMuchIn(each);
            for (auto const& each: _effects.mismatches)
            {
                auto fix = std::vector<TextEdit> {};
                auto const* const written = each.written ? _places.functionTypeAt(*each.written) : nullptr;
                auto const canFix = each.reason == EffectMismatch::Reason::Effects && each.helper.empty();
                if (written != nullptr && canFix)
                    fix = correctedType(*written, *each.written, needed.at(*each.written));
                _found.push_back(
                    { .diagnostic = { .severity = Severity::Error,
                                      .message = messageFor(each),
                                      .file = {},
                                      .range = each.range,
                                      .hint = each.helper.empty()
                                                  ? hintFor(each, written)
                                                  : std::format("move '{}' to the top level", each.helper),
                                      .fix = std::move(fix) },
                      .notes = {} });
            }
        }

        /// @return `takes a pure one`, or what else is allowed.
        [[nodiscard]] static std::string takes(EffectSet allowed)
        {
            return allowed.empty() ? "takes a pure one"
                                   : std::format("takes one that uses only {}", inWords(allowed));
        }

        /// @return Whether a name is that of a case or type, and not that of a function or field.
        [[nodiscard]] static bool isCapitalized(std::string_view name)
        {
            return !name.empty() && name.front() >= 'A' && name.front() <= 'Z';
        }

        [[nodiscard]] static std::string messageFor(EffectMismatch const& mismatch)
        {
            using Kind = EffectMismatch::Kind;
            using Reason = EffectMismatch::Reason;
            if (mismatch.kind == Kind::TooLarge)
                return "the type of this is too large, so nothing is known about the functions in it";
            if (mismatch.kind == Kind::Text)
                return std::format("'{}' makes a text of this, so it cannot hold a ref", mismatch.taker);
            auto const tooMuch = tooMuchIn(mismatch);
            if (mismatch.kind == Kind::Lazy || mismatch.kind == Kind::Seq)
            {
                auto const word = mismatch.kind == Kind::Lazy ? "a 'lazy'" : "a 'seq'";
                if (mismatch.reason == Reason::Ref)
                    return std::format("{} has to be pure, but this uses the ref '{}'", word, mismatch.what);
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
                return std::format("'{0}' gives out a function that calls '{1}', so the type of '{1}' has to "
                                   "state its effects",
                                   mismatch.taker,
                                   mismatch.what);
            auto const what = mismatch.reason == Reason::Effects
                                  ? std::format("this function uses {}", inWords(tooMuch))
                                  : std::format("the effects of '{}' are not known", mismatch.what);
            if (mismatch.kind == Kind::Written)
                return mismatch.allowed.empty()
                           ? std::format("{}, but its written type says that it is pure", what)
                           : std::format("{}, but its written type says that it uses only {}",
                                         what,
                                         inWords(mismatch.allowed));
            auto const isField = mismatch.kind == Kind::Field && !isCapitalized(mismatch.taker);
            auto const taker =
                mismatch.taker.empty() ? std::string { "its place" } : std::format("'{}'", mismatch.taker);
            return std::format(
                "{}, but {}{} {}", what, isField ? "the field " : "", taker, takes(mismatch.allowed));
        }

        /// @param written The type that would have to change; null if it is not in this file.
        [[nodiscard]] std::string hintFor(EffectMismatch const& mismatch,
                                          WrittenFunctionType const* written) const
        {
            using Kind = EffectMismatch::Kind;
            using Reason = EffectMismatch::Reason;
            if (mismatch.kind == Kind::TooLarge)
                return "write a type with a name of its own for its parts";
            if (mismatch.kind == Kind::Text)
                return mismatch.what.empty() ? std::string {}
                                             : std::format("give it the content: {}.value", mismatch.what);
            if (mismatch.reason == Reason::Ref)
                return std::format("read its value before the '{}'",
                                   mismatch.kind == Kind::Seq ? "seq" : "lazy");
            if (mismatch.reason == Reason::Parameter)
                return hintForParameter(mismatch);
            if (mismatch.kind == Kind::Lazy)
                return "make it a function: fun () -> …";
            if (mismatch.kind == Kind::Seq)
                return "read what is needed before the 'seq'";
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
            auto const allowed = mismatch.kind == EffectMismatch::Kind::Seq ? EffectSet {} : mismatch.allowed;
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
        EffectPlaces _places;
        Reports& _reports;
        std::vector<Finding> _found;
        std::unordered_map<syntax::NodeId, std::size_t> _reported; ///< The findings about functions.
        std::vector<Caller> _callers;
    };
} // namespace

void checkEffects(RuleInput const& input,
                  EffectsOfFile const& effects,
                  Endings const& endings,
                  EffectPlace place,
                  Reports& reports)
{
    EffectRules { input, effects, endings, place, reports }.run();
}

} // namespace endo::frontend
