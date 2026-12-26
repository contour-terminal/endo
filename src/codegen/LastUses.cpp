// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <concepts>
#include <cstddef>
#include <iterator>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <variant>

#include <codegen/LastUses.hpp>

namespace endo::codegen
{

using namespace typedtree;

namespace
{
    /// @return What is in one of the sets.
    Locals either(Locals left, Locals const& right)
    {
        left.insert(right.begin(), right.end());
        return left;
    }

    /// @return What is in the first set, but not in the second.
    Locals without(Locals const& all, Locals const& some)
    {
        auto result = Locals {};
        std::ranges::set_difference(all, some, std::inserter(result, result.end()));
        return result;
    }

    /// Goes through a function from its end to its start. "Live" are the locals whose value something behind
    /// can use.
    class Walk
    {
      public:
        Walk(Tree const& tree, LastUses& result, Locals lent, ValueEnd end):
            _tree { tree }, _result { result }, _lent { std::move(lent) }, _end { end }
        {
        }

        /// @param body The body of a function.
        /// @param params What it has to release.
        void function(ExprId body, Locals const& params) { start(body, params, named(body, params, {})); }

        /// @return The first expression that is not supported, if there is one.
        [[nodiscard]] std::optional<ExprId> unsupported() const noexcept { return _unsupported; }

      private:
        /// Where a `break`, `continue` or `exitWith` goes.
        struct Goal
        {
            Locals live;             ///< What is live there.
            std::size_t waiting = 0; ///< How many operands wait there, too.
            std::size_t endings = 0; ///< How many endings are around it, too.
            Locals named;            ///< What still has its name there, see _named.
        };

        /// What still runs on each way out of a block that closes something, or of a `tryFinally`.
        struct Ending
        {
            ExprId expr {}; ///< The block or the `tryFinally`.
            Locals uses;    ///< What has to have a value when it starts.
            Locals keeps;   ///< What has one when it is done. Cleanup keeps nothing: it takes the values out.
        };

        struct Loop
        {
            Goal end;  ///< Behind the loop.
            Goal next; ///< The next round.
        };

        /// Notes what a path releases at its start.
        /// @param path The first expression of the path.
        /// @param held What the locals hold when it starts.
        /// @param live What is live there.
        void start(ExprId path, Locals const& held, Locals const& live)
        {
            note(_result.atStart, path, without(held, live));
        }

        static void note(std::map<ExprId, Locals>& where, ExprId expr, Locals released)
        {
            // A loop is gone through several times, and what was found last is right.
            if (released.empty())
                where.erase(expr);
            else
                where.insert_or_assign(expr, std::move(released));
        }

        /// @param local A local that is used.
        /// @param live What is live behind the use; then what is live before it.
        LocalUse use(LocalId local, Locals& live) const
        {
            if (_lent.contains(local))
                return LocalUse::Copies;
            return live.insert(local).second ? LocalUse::Moves : LocalUse::Copies;
        }

        /// Goes through an expression with which names end.
        /// @param names The names, which have a value when it starts.
        /// @return What is live before it.
        Locals named(ExprId id, Locals const& names, Locals const& live)
        {
            if (_end == ValueEnd::WithLastUse)
                return before(id, live);
            auto const around = _named;
            _named.insert(names.begin(), names.end());
            auto result = before(id, either(live, names));
            _named = around;
            endWith(id, names);
            return result;
        }

        /// Notes that names end with an expression. More of them can.
        void endWith(ExprId id, Locals const& names)
        {
            if (!names.empty())
                _result.atEnd[id].insert(names.begin(), names.end());
        }

        /// The value of a `let` or `assign` goes into a local.
        void give(ExprId id, LocalId local, Locals& live)
        {
            if (live.erase(local) == 0)
                _result.unused.insert(id);
            else
                _result.unused.erase(id);
        }

        /// @return A place outside of all that is around here now.
        [[nodiscard]] Goal goalHere(Locals live) const
        {
            return { .live = std::move(live),
                     .waiting = _waiting.size(),
                     .endings = _endings.size(),
                     .named = _named };
        }

        /// Notes what an exit leaves behind.
        /// @param value The value that goes with it, if there is one.
        /// @return What is live before it.
        Locals leave(ExprId id, Goal const& goal, std::optional<ExprId> value = std::nullopt)
        {
            _result.leftBehind.insert_or_assign(id, waitingFrom(goal.waiting));
            auto live = goal.live;
            auto after = std::map<ExprId, Locals> {};
            for (auto const& ending: _endings | std::views::drop(goal.endings))
            {
                if (auto released = without(ending.keeps, live); !released.empty())
                    after.emplace(ending.expr, std::move(released));
                live = beforeEnding(ending, live);
            }
            _result.afterExit.insert_or_assign(id, std::move(after));
            // The rest has its value until here, and no ending needs it.
            auto const left = without(without(_named, goal.named), live);
            if (value)
                endWith(*value, left);
            else
                note(_result.atExit, id, left);
            return either(std::move(live), left);
        }

        /// @param live What is live behind an ending.
        /// @return What is live before it.
        [[nodiscard]] static Locals beforeEnding(Ending const& ending, Locals const& live)
        {
            return either(without(live, ending.keeps), ending.uses);
        }

        /// @return The operands that wait, without the first ones.
        [[nodiscard]] std::vector<ExprId> waitingFrom(std::size_t first) const
        {
            auto const left = _waiting | std::views::drop(first);
            return { left.begin(), left.end() };
        }

        /// @return What is live where a check fails: only the endings around it still run.
        [[nodiscard]] Locals liveInFailure() const
        {
            auto live = Locals {};
            for (auto const& ending: _endings)
                live = beforeEnding(ending, live);
            return live;
        }

        /// Goes through operands, each of which waits until the last one is there.
        Locals operands(std::span<ExprId const> all, Locals live)
        {
            auto const waiting = _waiting.size();
            _waiting.insert(_waiting.end(), all.begin(), all.end());
            for (auto const id: all | std::views::reverse)
            {
                _waiting.pop_back();
                live = before(id, live);
            }
            _waiting.resize(waiting);
            return live;
        }

        /// The names that a pattern binds.
        void namesOf(PatternId id, Locals& names) const
        {
            auto const& pattern = _tree.pattern(id);
            if (auto const* const bind = std::get_if<BindPattern>(&pattern.kind))
                names.insert(bind->local);
            else if (auto const* const as = std::get_if<AsPattern>(&pattern.kind))
                names.insert(as->local);
            for (auto const child: pattern.children)
                namesOf(child, names);
        }

        /// Goes through arms, of which the first that matches is taken. Until then, all that any of them uses
        /// is still held, since nobody knows which one it will be. So a guard moves only names of its own
        /// pattern.
        /// @param value What they are matched with, which waits until one is taken.
        /// @param live What is live behind them.
        /// @return What is live before the first.
        Locals arms(std::span<Arm const> all, ExprId value, Locals const& live)
        {
            // Once for each body, since nothing found later changes them, and they can hold further arms.
            auto inBodies = std::vector<Locals> {};
            for (auto const& arm: all)
            {
                auto names = Locals {};
                namesOf(arm.pattern, names);
                inBodies.push_back(named(arm.body, names, live));
            }

            auto held = Locals {};
            while (true)
            {
                auto found = held;
                for (auto const& [arm, inBody]: std::views::zip(all, inBodies))
                    found.merge(oneArm(arm, value, held, inBody));
                if (found == held)
                    return held;
                held = std::move(found);
            }
        }

        /// @param held What is live before the arms, as far as that is known.
        /// @param inBody What is live before its body.
        /// @return What is live before this arm.
        Locals oneArm(Arm const& arm, ExprId value, Locals const& held, Locals const& inBody)
        {
            auto names = Locals {};
            namesOf(arm.pattern, names);
            auto inArm = inBody;
            if (arm.guard)
            {
                auto const behindGuard = either(inBody, held);
                start(arm.body, behindGuard, inBody);
                note(_result.whenRefused, *arm.guard, without(behindGuard, held));
                _waiting.push_back(value);
                auto const around = _named;
                if (_end == ValueEnd::WithItsName)
                    _named.insert(names.begin(), names.end());
                inArm = before(*arm.guard, behindGuard);
                _named = around;
                _waiting.pop_back();
            }
            start(arm.guard.value_or(arm.body), either(held, names), inArm);
            return without(inArm, names);
        }

        /// Goes through a loop until nothing changes.
        /// @param id The loop.
        /// @param body What it repeats.
        /// @param condition What it computes before each round, if it does.
        /// @param local What gets a new value for each round, if there is one.
        /// @param live What is live behind it.
        /// @return What is live before the first round.
        Locals loop(ExprId id,
                    ExprId body,
                    std::optional<ExprId> condition,
                    std::optional<LocalId> local,
                    Locals const& live)
        {
            // From nothing, since a condition that always leaves the function does not even need what is live
            // behind.
            auto head = Locals {};
            auto names = Locals {};
            if (local)
                names.insert(*local);
            while (true)
            {
                _loops.push_back({ .end = goalHere(live), .next = goalHere(head) });
                auto const inBody = named(body, names, head);
                _loops.pop_back();

                auto const outside = without(inBody, names);
                auto const decided = either(outside, live);
                start(body, either(decided, names), inBody);
                note(_result.whenSkipped, id, without(decided, live));
                auto found = condition ? before(*condition, decided) : decided;
                if (found == head)
                    return head;
                head = std::move(found);
            }
        }

        /// @param captures What a function value keeps.
        /// @param group If it is recursive, its own name and those of the functions that are defined with it.
        /// @return What is live before it is made.
        Locals keep(ExprId id, std::vector<LocalId> const& captures, Locals live, Locals const& group = {})
        {
            auto uses = std::vector<LocalUse>(captures.size());
            for (auto const index: std::views::iota(std::size_t { 0 }, captures.size()) | std::views::reverse)
                uses[index] = group.contains(captures[index]) ? LocalUse::Itself : use(captures[index], live);
            _result.captures.insert_or_assign(id, std::move(uses));
            return live;
        }

        /// Goes through the body of a function value, which is a function of its own.
        void inside(ExprId body, std::vector<LocalId> const& captures, Locals const& params)
        {
            auto walk = Walk { _tree, _result, Locals { captures.begin(), captures.end() }, _end };
            walk.function(body, params);
            if (!_unsupported)
                _unsupported = walk.unsupported();
        }

        /// @param id An expression.
        /// @param live What is live behind it.
        /// @return What is live before it.
        Locals before(ExprId id, Locals const& live)
        {
            auto const& expr = _tree.expr(id);
            return std::visit([&](auto const& kind) { return walk(id, expr, kind, live); }, expr.kind);
        }

        /// All that only computes its operands, from the first to the last.
        template <typename Kind>
        Locals walk(ExprId, Expr const& expr, Kind const&, Locals const& live)
        {
            return operands(expr.children, live);
        }

        Locals walk(ExprId id, Expr const&, LocalExpr const& local, Locals const& live)
        {
            auto result = live;
            _result.uses.insert_or_assign(id, use(local.local, result));
            return result;
        }

        Locals walk(ExprId id, Expr const& expr, BlockExpr const& block, Locals const& live)
        {
            auto ending = Ending { .expr = id, .uses = {}, .keeps = {} };
            for (auto const& cleanup: block.cleanup)
            {
                ending.uses.insert(cleanup.local);
                if (cleanup.when)
                    ending.uses.insert(*cleanup.when);
            }
            // What the block closes ends there.
            auto const names =
                _end == ValueEnd::WithItsName ? without(namesOf(expr), ending.uses) : Locals {};
            auto const around = _named;
            _named.insert(names.begin(), names.end());
            auto result = either(either(live, ending.uses), names);
            for (auto const child: expr.children | std::views::reverse)
            {
                // Before a local has its value, nothing closes it.
                if (auto const* const let = std::get_if<LetExpr>(&_tree.expr(child).kind))
                    ending.uses.erase(let->local);
                _named = without(_named, namesGivenBy(child));
                _endings.push_back(ending);
                result = before(child, result);
                _endings.pop_back();
            }
            _named = around;
            endWith(id, names);
            return result;
        }

        /// @return The names that a statement gives a value.
        [[nodiscard]] Locals namesGivenBy(ExprId statement) const
        {
            auto const& kind = _tree.expr(statement).kind;
            if (auto const* const let = std::get_if<LetExpr>(&kind))
                return { let->local };
            auto names = Locals {};
            if (auto const* const functions = std::get_if<LetRecExpr>(&kind))
                for (auto const& name: functions->names)
                    names.insert(name.local);
            return names;
        }

        /// @return The names of the statements of a block.
        [[nodiscard]] Locals namesOf(Expr const& block) const
        {
            auto names = Locals {};
            for (auto const child: block.children)
                names.merge(namesGivenBy(child));
            return names;
        }

        Locals walk(ExprId id, Expr const& expr, LetExpr const& let, Locals const& live)
        {
            auto result = live;
            give(id, let.local, result);
            return before(expr.children.front(), result);
        }

        Locals walk(ExprId id, Expr const& expr, AssignExpr const& assign, Locals const& live)
        {
            auto result = live;
            // A top-level value is no local: whoever assigns to it releases what it had.
            if (auto const* const local = std::get_if<LocalRef>(&assign.target))
            {
                if (_named.contains(local->local))
                    _result.replacing.insert(id);
                else
                    give(id, local->local, result);
            }
            return before(expr.children.front(), result);
        }

        Locals walk(ExprId, Expr const& expr, IfExpr const&, Locals const& live)
        {
            auto const yes = before(expr.children[1], live);
            auto const no = before(expr.children[2], live);
            auto const both = either(yes, no);
            start(expr.children[1], both, yes);
            start(expr.children[2], both, no);
            return before(expr.children.front(), both);
        }

        Locals walk(ExprId id, Expr const& expr, AndExpr const&, Locals const& live)
        {
            return shortcut(id, expr, live);
        }

        Locals walk(ExprId id, Expr const& expr, OrExpr const&, Locals const& live)
        {
            return shortcut(id, expr, live);
        }

        /// An `and` or `or`, whose right side is not always computed.
        Locals shortcut(ExprId id, Expr const& expr, Locals const& live)
        {
            auto const right = before(expr.children[1], live);
            auto const both = either(live, right);
            start(expr.children[1], both, right);
            note(_result.whenSkipped, id, without(both, live));
            return before(expr.children.front(), both);
        }

        Locals walk(ExprId, Expr const& expr, MatchExpr const& match, Locals const& live)
        {
            auto const value = expr.children.front();
            return before(value, arms(match.arms, value, live));
        }

        Locals walk(ExprId id, Expr const& expr, TryWithExpr const& handled, Locals const& live)
        {
            auto const handlers = arms(handled.arms, id, live);
            _handlers.insert_or_assign(handled.number, goalHere(handlers));
            return before(expr.children.front(), live);
        }

        Locals walk(ExprId id, Expr const& expr, ExitWithExpr const& exit, Locals const&)
        {
            auto const goal = exit.target ? _handlers.at(*exit.target) : Goal {};
            return before(expr.children.front(), leave(id, goal, expr.children.front()));
        }

        Locals walk(ExprId id, Expr const&, BreakExpr const&, Locals const&)
        {
            return leave(id, _loops.back().end);
        }

        Locals walk(ExprId id, Expr const&, ContinueExpr const&, Locals const&)
        {
            return leave(id, _loops.back().next);
        }

        /// The program ends here, and only what closes something still runs.
        Locals walk(ExprId, Expr const&, UnreachableExpr const&, Locals const&)
        {
            return either(liveInFailure(), _named);
        }

        Locals walk(ExprId id, Expr const& expr, CallDirectExpr const& call, Locals const& live)
        {
            return called(id, expr, call.position, live);
        }

        Locals walk(ExprId id, Expr const& expr, CallIndirectExpr const& call, Locals const& live)
        {
            return called(id, expr, call.position, live);
        }

        Locals called(ExprId id, Expr const& expr, CallPosition position, Locals const& live)
        {
            // Nothing is left of the function behind a tail call.
            if (position == CallPosition::Tail)
                note(_result.atExit, id, _named);
            return operands(expr.children, live);
        }

        Locals walk(ExprId id, Expr const& expr, WhileExpr const&, Locals const& live)
        {
            return loop(id, expr.children[1], expr.children[0], std::nullopt, live);
        }

        Locals walk(ExprId id, Expr const& expr, ForRangeExpr const& range, Locals const& live)
        {
            auto const limits = std::span { expr.children }.first(3);
            return operands(limits, loop(id, expr.children[3], std::nullopt, range.local, live));
        }

        Locals walk(ExprId id, Expr const& expr, ForListExpr const& list, Locals const& live)
        {
            return overElements(id, expr, list.local, live);
        }

        Locals walk(ExprId id, Expr const& expr, ForSeqExpr const& elements, Locals const& live)
        {
            return overElements(id, expr, elements.local, live);
        }

        /// A loop over something that waits until the loop ends, however that is. The loop releases it.
        Locals overElements(ExprId id, Expr const& expr, LocalId local, Locals const& live)
        {
            _waiting.push_back(expr.children[0]);
            auto const head = loop(id, expr.children[1], std::nullopt, local, live);
            _waiting.pop_back();
            return before(expr.children[0], head);
        }

        Locals walk(ExprId id, Expr const& expr, LambdaExpr const& lambda, Locals const& live)
        {
            auto params = Locals {};
            for (auto const& param: lambda.params)
                params.insert(param.local);
            auto const group = std::exchange(_group, {});
            // A call takes what the function value keeps into locals, so that the value can end before a tail
            // call.
            params.insert(lambda.captures.begin(), lambda.captures.end());
            inside(expr.children.front(), {}, params);
            return keep(id, lambda.captures, live, group);
        }

        Locals walk(ExprId id, Expr const& expr, LazyExpr const& lazy, Locals const& live)
        {
            // As for a call of a function value.
            inside(expr.children.front(), {}, Locals { lazy.captures.begin(), lazy.captures.end() });
            return keep(id, lazy.captures, live);
        }

        Locals walk(ExprId id, Expr const& expr, LetRecExpr const& functions, Locals const& live)
        {
            auto result = live;
            auto group = Locals {};
            auto unused = Locals {};
            for (auto const& name: functions.names)
            {
                group.insert(name.local);
                if (result.erase(name.local) == 0)
                    unused.insert(name.local);
            }
            _result.unusedFunctions.insert_or_assign(id, std::move(unused));
            for (auto const lambda: expr.children | std::views::reverse)
            {
                _group = group;
                result = before(lambda, result);
            }
            return result;
        }

        Locals walk(ExprId id, Expr const& expr, SeqExpr const& seq, Locals const& live)
        {
            inside(expr.children.front(), seq.captures, {});
            return keep(id, seq.captures, live);
        }

        Locals walk(ExprId id, Expr const& expr, YieldExpr const&, Locals const& live)
        {
            _result.whenAbandoned.insert_or_assign(id,
                                                   HeldBySequence { .locals = live, .operands = _waiting });
            return before(expr.children.front(), live);
        }

        Locals walk(ExprId id, Expr const& expr, YieldAllExpr const&, Locals const& live)
        {
            _result.whenAbandoned.insert_or_assign(id,
                                                   HeldBySequence { .locals = live, .operands = _waiting });
            return before(expr.children.front(), live);
        }

        Locals walk(ExprId id, Expr const& expr, TryFinallyExpr const&, Locals const& live)
        {
            // It runs on every way out, on each of which something else is live. So it keeps a value in each
            // local from outside that it reads or changes, and behind it, each way releases what it does not
            // need. What the endings around it use is kept, too: a check in the part can fail, and then only
            // they still run. Otherwise the way on would end it, as something that only the failure needs.
            auto const last = expr.children[1];
            auto names = Names {};
            namesIn(last, names);
            auto const own = without(without(either(names.used, names.assigned), names.bound), _lent);
            auto const keeps = either(either(own, liveInFailure()), _named);
            auto part = Walk { _tree, _result, _lent, _end };
            part._endings = _endings;
            part._named = _named;
            auto const uses = part.before(last, keeps);
            if (!_unsupported)
                _unsupported = part.unsupported();

            auto const ending = Ending { .expr = id, .uses = uses, .keeps = keeps };
            note(_result.afterFinally, id, without(keeps, live));
            _endings.push_back(ending);
            auto result = before(expr.children.front(), beforeEnding(ending, live));
            _endings.pop_back();
            return result;
        }

        Locals walk(ExprId, Expr const&, CommandExpr const& command, Locals const& live)
        {
            return operands(operandsOf(command), live);
        }

        /// The locals in an expression.
        struct Names
        {
            Locals used;
            Locals assigned;
            Locals bound;
        };

        void namesIn(ExprId id, Names& names) const
        {
            auto const& expr = _tree.expr(id);
            std::visit([&](auto const& kind) { addNames(kind, names); }, expr.kind);
            for (auto const child: expr.children)
                namesIn(child, names);
            for (auto const& arm: armsOf(expr))
            {
                namesOf(arm.pattern, names.bound);
                if (arm.guard)
                    namesIn(*arm.guard, names);
                namesIn(arm.body, names);
            }
            if (auto const* const command = std::get_if<CommandExpr>(&expr.kind))
                for (auto const operand: operandsOf(*command))
                    namesIn(operand, names);
        }

        template <typename Kind>
        static void addNames(Kind const& kind, Names& names)
        {
            if constexpr (std::same_as<Kind, LocalExpr>)
            {
                names.used.insert(kind.local);
            }
            else if constexpr (std::same_as<Kind, AssignExpr>)
            {
                if (auto const* const local = std::get_if<LocalRef>(&kind.target))
                    names.assigned.insert(local->local);
            }
            else if constexpr (std::same_as<Kind, LetRecExpr>)
            {
                for (auto const& name: kind.names)
                    names.bound.insert(name.local);
            }
            else if constexpr (std::same_as<Kind, LambdaExpr>)
            {
                for (auto const& param: kind.params)
                    names.bound.insert(param.local);
            }
            else if constexpr (requires(Kind const& each) {
                                   { each.local } -> std::same_as<LocalId const&>;
                               })
            {
                names.bound.insert(kind.local);
            }
        }

        Locals refuse(ExprId id)
        {
            if (!_unsupported)
                _unsupported = id;
            return {};
        }

        Tree const& _tree;
        LastUses& _result;
        Locals _lent;                    ///< See findLastUses().
        ValueEnd _end;                   ///< See findLastUses().
        Locals _named;                   ///< What keeps its value until its name ends, of what has one here.
        std::vector<ExprId> _waiting;    ///< The operands that wait at this place.
        std::vector<Loop> _loops;        ///< The loops around this place, the innermost last.
        std::vector<Ending> _endings;    ///< What runs on the way out, the innermost last.
        Locals _group;                   ///< The names of the recursive functions of which one comes next.
        std::map<TryId, Goal> _handlers; ///< Those of each `tryWith` around it.
        std::optional<ExprId> _unsupported; ///< See unsupported().
    };
} // namespace

std::expected<LastUses, UnsupportedForCounting> findLastUses(
    Tree const& tree, ExprId body, Locals const& params, Locals const& lent, ValueEnd end)
{
    auto result = LastUses {};
    auto walk = Walk { tree, result, lent, end };
    walk.function(body, params);
    if (auto const expr = walk.unsupported())
        return std::unexpected { UnsupportedForCounting { .expr = *expr } };
    return result;
}

} // namespace endo::codegen
