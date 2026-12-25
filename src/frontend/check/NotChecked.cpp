// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <span>
#include <string_view>
#include <unordered_map>
#include <utility>

#include <frontend/check/ClauseFinder.hpp>
#include <frontend/check/EffectPlaces.hpp>
#include <frontend/check/NotChecked.hpp>
#include <frontend/check/RuleWalk.hpp>
#include <frontend/check/TypeConditions.hpp>

namespace endo::frontend
{

namespace
{
    /// A clause and its word.
    struct ClauseWord
    {
        syntax::ClauseKind kind {};
        std::string_view word;
    };

    constexpr auto ClauseWords = std::array {
        ClauseWord { .kind = syntax::ClauseKind::Requires, .word = "requires" },
        ClauseWord { .kind = syntax::ClauseKind::Ensures, .word = "ensures" },
        ClauseWord { .kind = syntax::ClauseKind::Invariant, .word = "invariant" },
        ClauseWord { .kind = syntax::ClauseKind::Decreases, .word = "decreases" },
    };

    /// @return The word that such a clause starts with.
    [[nodiscard]] std::string_view wordOf(syntax::ClauseKind kind)
    {
        auto const rows = std::span { ClauseWords };
        auto const row = std::ranges::find(rows, kind, &ClauseWord::kind);
        return row == rows.end() ? std::string_view { "clause" } : row->word;
    }

    /// Collects the clauses that nothing checks. The others have marks in the tree.
    class ClauseWalk: public RuleWalk
    {
      public:
        void found(syntax::Stmt const& /*whole*/, syntax::Let const& node)
        {
            for (auto const& binding: node.bindings)
                add(binding);
        }

        void found(syntax::Stmt const& /*whole*/, syntax::PropertyDecl const& node)
        {
            for (auto const& accessor: node.accessors)
                add(accessor.function);
        }

        void found(syntax::Stmt const& /*whole*/, syntax::While const& node) { addMeasures(node.clauses); }

        void found(syntax::Stmt const& /*whole*/, syntax::For const& node) { addMeasures(node.clauses); }

        void found(syntax::Stmt const& /*whole*/, syntax::TypeDecl const& node)
        {
            if (node.condition && !isLifted(node))
                add(node.condition->range, "where");
        }

        void found(syntax::TypeExpr const& /*whole*/, syntax::ConditionedType const& node)
        {
            if (node.condition)
                add(node.condition->range, "where");
        }

        void found(syntax::TypeExpr const& whole, syntax::NamedType const& node)
        {
            if (node.condition == syntax::ValueCondition::Open)
                add(whole.range, "where");
        }

        /// @return What was found, in the order of the places. Can be called once.
        [[nodiscard]] std::vector<Waiting> take()
        {
            std::ranges::stable_sort(_entries, {}, &Waiting::range);
            return std::move(_entries);
        }

      private:
        /// Of a function, the running program checks all but the measure. A value has no place for such
        /// checks.
        void add(syntax::Binding const& binding)
        {
            if (!binding.parameters.empty())
            {
                addMeasures(binding.clauses);
                return;
            }
            // The value of a definition can be looked at too, but not what a whole `fun` gives.
            auto const isValue = wholeLambda(binding) == nullptr;
            for (auto const& clause: binding.clauses.conditions)
                if (!isValue || clause.kind != syntax::ClauseKind::Ensures)
                    add(clause.range, wordOf(clause.kind));
        }

        void addMeasures(syntax::Clauses const& clauses)
        {
            for (auto const& clause: clauses.conditions)
                if (clause.kind == syntax::ClauseKind::Decreases)
                    add(clause.range, wordOf(clause.kind));
        }

        void add(SourceRange range, std::string_view word)
        {
            _entries.push_back(
                { .kind = WaitingKind::Clause, .word = std::string { word }, .name = {}, .range = range });
        }

        std::vector<Waiting> _entries;
    };

    /// Collects each loop that waits for a proof.
    class LoopWalk: public RuleWalk
    {
      public:
        /// @param endings What ends; must outlive this object.
        /// @param entries Receives the loops; must outlive this object.
        LoopWalk(Endings const& endings, std::vector<Waiting>& entries):
            _endings { endings }, _entries { entries }
        {
        }

        void found(syntax::Stmt const& whole, syntax::While const& node)
        {
            if (waits(_endings.loops, whole.id))
                _entries.push_back({ .kind = WaitingKind::Ending,
                                     .word = "loop",
                                     .name = {},
                                     .range = whole.range,
                                     .measure = measureOf(node.clauses) });
        }

        /// @return The place of a `decreases`.
        [[nodiscard]] static std::optional<SourceRange> measureOf(syntax::Clauses const& clauses)
        {
            for (auto const& clause: clauses.conditions)
                if (clause.kind == syntax::ClauseKind::Decreases)
                    return clause.range;
            return std::nullopt;
        }

        /// @return Whether something waits for a proof.
        [[nodiscard]] static bool waits(std::unordered_map<syntax::NodeId, EndingOf> const& endings,
                                        syntax::NodeId node)
        {
            auto const known = endings.find(node);
            return known != endings.end() && known->second.ending == Ending::WaitsForProof;
        }

      private:
        Endings const& _endings;
        std::vector<Waiting>& _entries;
    };

    /// The effects that set no limit to what a program does.
    constexpr auto UnlimitedEffects =
        std::to_array<typedtree::Effect>({ typedtree::Effect::Process, typedtree::Effect::Diverge });

    /// Collects each `let manual`.
    class ManualWalk: public RuleWalk
    {
      public:
        /// @param places Receives the places; must outlive this object.
        explicit ManualWalk(std::vector<SourceRange>& places): _places { places } {}

        void found(syntax::Stmt const& whole, syntax::Let const& node)
        {
            if (node.kind == syntax::LetKind::Manual)
                _places.push_back(whole.range);
        }

      private:
        std::vector<SourceRange>& _places;
    };
} // namespace

std::vector<Waiting> findClauses(syntax::File const& file)
{
    auto walk = ClauseWalk {};
    walk.visitAll(file);
    return walk.take();
}

std::vector<Waiting> findWaiting(syntax::File const& file, typedtree::FileKind kind, Endings const& endings)
{
    auto entries = findClauses(file);
    std::erase_if(entries,
                  [](Waiting const& each) { return each.word == wordOf(syntax::ClauseKind::Decreases); });
    auto loops = LoopWalk { endings, entries };
    loops.visitAll(file);
    auto const places = EffectPlaces { file, kind };
    for (auto const& function: places.definitions())
    {
        auto const& target = *function.binding->target;
        if (LoopWalk::waits(endings.functions, target.id))
            entries.push_back({ .kind = WaitingKind::Ending,
                                .word = "recursion",
                                .name = function.name,
                                .range = target.range,
                                .measure = LoopWalk::measureOf(function.binding->clauses) });
    }
    std::ranges::stable_sort(entries, {}, &Waiting::range);
    return entries;
}

std::vector<EffectUse> findUnlimitedEffects(syntax::File const& file,
                                            typedtree::FileKind kind,
                                            std::optional<EffectsOfFile> const& effects)
{
    auto uses = std::vector<EffectUse> {};
    auto const add = [&](SourceRange const& range, typedtree::Effect effect, EffectOrigin origin) {
        if (std::ranges::contains(UnlimitedEffects, effect))
            uses.push_back({ .range = range, .effect = effect, .origin = origin });
    };
    auto const addDeclared = [&](syntax::EffectList const& list) {
        for (auto const& each: list.effects)
            if (auto const effect = typedtree::effectNamed(each.name))
                add(list.range, *effect, EffectOrigin::Declared);
    };
    auto const addFound = [&](BodyEffects const& body) {
        for (auto const& cause: body.causes)
            add(cause.range, cause.effect, EffectOrigin::Found);
    };

    if (file.uses)
        addDeclared(*file.uses);
    auto const places = EffectPlaces { file, kind };
    for (auto const* const list: places.lists())
        addDeclared(*list);
    if (effects)
    {
        addFound(effects->main);
        for (auto const& [_, body]: effects->bodies)
            addFound(body);
    }

    // A function and the one around it can have the same cause.
    std::ranges::sort(uses);
    auto const repeated = std::ranges::unique(uses);
    uses.erase(repeated.begin(), repeated.end());
    return uses;
}

std::vector<SourceRange> findManualResources(syntax::File const& file)
{
    auto places = std::vector<SourceRange> {};
    auto walk = ManualWalk { places };
    walk.visitAll(file);
    return places;
}

} // namespace endo::frontend
