// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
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
        Walk(Tree const& tree, LastUses& result, Locals lent):
            _tree { tree }, _result { result }, _lent { std::move(lent) }
        {
        }

        /// @param body The body of a function.
        /// @param params What it has to release.
        void function(ExprId body, Locals const& params) { start(body, params, before(body, {})); }

        /// @return The first expression that is not supported, if there is one.
        [[nodiscard]] std::optional<ExprId> unsupported() const noexcept { return _unsupported; }

      private:
        /// Where a `break`, `continue` or `exitWith` goes.
        struct Goal
        {
            Locals live;             ///< What is live there.
            std::size_t waiting = 0; ///< How many operands wait there, too.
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

        /// The value of a `let` or `assign` goes into a local.
        void give(ExprId id, LocalId local, Locals& live)
        {
            if (live.erase(local) == 0)
                _result.unused.insert(id);
            else
                _result.unused.erase(id);
        }

        /// Notes the operands that an exit leaves behind.
        Locals leave(ExprId id, Goal const& goal)
        {
            auto const left = _waiting | std::views::drop(goal.waiting);
            _result.leftBehind.insert_or_assign(id, std::vector<ExprId>(left.begin(), left.end()));
            return goal.live;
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
            auto held = Locals {};
            while (true)
            {
                auto found = held;
                for (auto const& arm: all)
                    found.merge(oneArm(arm, value, held, live));
                if (found == held)
                    return held;
                held = std::move(found);
            }
        }

        /// @param held What is live before the arms, as far as that is known.
        /// @return What is live before this arm.
        Locals oneArm(Arm const& arm, ExprId value, Locals const& held, Locals const& live)
        {
            auto names = Locals {};
            namesOf(arm.pattern, names);
            auto const inBody = before(arm.body, live);
            auto inArm = inBody;
            if (arm.guard)
            {
                auto const behindGuard = either(inBody, held);
                start(arm.body, behindGuard, inBody);
                note(_result.whenRefused, *arm.guard, without(behindGuard, held));
                _waiting.push_back(value);
                inArm = before(*arm.guard, behindGuard);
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
            while (true)
            {
                _loops.push_back({ .end = { .live = live, .waiting = _waiting.size() },
                                   .next = { .live = head, .waiting = _waiting.size() } });
                auto const inBody = before(body, head);
                _loops.pop_back();

                auto outside = inBody;
                auto names = Locals {};
                if (local)
                {
                    outside.erase(*local);
                    names.insert(*local);
                }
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
        /// @return What is live before it is made.
        Locals keep(ExprId id, std::vector<LocalId> const& captures, Locals live)
        {
            auto uses = std::vector<LocalUse>(captures.size());
            for (auto const index: std::views::iota(std::size_t { 0 }, captures.size()) | std::views::reverse)
                uses[index] = use(captures[index], live);
            _result.captures.insert_or_assign(id, std::move(uses));
            return live;
        }

        /// Goes through the body of a function value, which is a function of its own.
        void inside(ExprId body, std::vector<LocalId> const& captures, Locals const& params)
        {
            auto walk = Walk { _tree, _result, Locals { captures.begin(), captures.end() } };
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
            if (!block.cleanup.empty())
                return refuse(id);
            auto result = live;
            for (auto const child: expr.children | std::views::reverse)
                result = before(child, result);
            return result;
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
                give(id, local->local, result);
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
            _handlers.insert_or_assign(handled.number, Goal { .live = handlers, .waiting = _waiting.size() });
            return before(expr.children.front(), live);
        }

        Locals walk(ExprId id, Expr const& expr, ExitWithExpr const& exit, Locals const&)
        {
            auto const goal = exit.target ? _handlers.at(*exit.target) : Goal {};
            return before(expr.children.front(), leave(id, goal));
        }

        Locals walk(ExprId id, Expr const&, BreakExpr const&, Locals const&)
        {
            return leave(id, _loops.back().end);
        }

        Locals walk(ExprId id, Expr const&, ContinueExpr const&, Locals const&)
        {
            return leave(id, _loops.back().next);
        }

        /// The program ends here, and nobody looks at its values any more.
        Locals walk(ExprId, Expr const&, UnreachableExpr const&, Locals const&) { return {}; }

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
            inside(expr.children.front(), lambda.captures, params);
            return keep(id, lambda.captures, live);
        }

        Locals walk(ExprId id, Expr const& expr, LazyExpr const& lazy, Locals const& live)
        {
            inside(expr.children.front(), lazy.captures, {});
            return keep(id, lazy.captures, live);
        }

        // Functions that use each other are a circle, which counting alone never releases.
        Locals walk(ExprId id, Expr const&, LetRecExpr const&, Locals const&) { return refuse(id); }

        // It stops in the middle and goes on later, or never.
        Locals walk(ExprId id, Expr const&, SeqExpr const&, Locals const&) { return refuse(id); }

        // Its end runs on several ways, on each of which something else is live.
        Locals walk(ExprId id, Expr const&, TryFinallyExpr const&, Locals const&) { return refuse(id); }

        Locals walk(ExprId id, Expr const&, CommandExpr const&, Locals const&) { return refuse(id); }

        Locals refuse(ExprId id)
        {
            if (!_unsupported)
                _unsupported = id;
            return {};
        }

        Tree const& _tree;
        LastUses& _result;
        Locals _lent;                       ///< See findLastUses().
        std::vector<ExprId> _waiting;       ///< The operands that wait at this place.
        std::vector<Loop> _loops;           ///< The loops around this place, the innermost last.
        std::map<TryId, Goal> _handlers;    ///< Those of each `tryWith` around it.
        std::optional<ExprId> _unsupported; ///< See unsupported().
    };
} // namespace

std::expected<LastUses, UnsupportedForCounting> findLastUses(Tree const& tree,
                                                             ExprId body,
                                                             Locals const& params,
                                                             Locals const& lent)
{
    auto result = LastUses {};
    auto walk = Walk { tree, result, lent };
    walk.function(body, params);
    if (auto const expr = walk.unsupported())
        return std::unexpected { UnsupportedForCounting { .expr = *expr } };
    return result;
}

} // namespace endo::codegen
