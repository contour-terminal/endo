// SPDX-License-Identifier: Apache-2.0
#include "ValidatorRoles.hpp"

#include <algorithm>
#include <array>
#include <ranges>
#include <utility>

namespace endo::typedtree::validation
{

namespace
{
    /// In the order of Role, which ruleOf() relies on.
    constexpr auto RoleRules = std::to_array<RoleRule>({
        { .role = Role::Operand, .tail = TailRule::Never, .evaluation = Evaluation::Certain },
        { .role = Role::Last, .tail = TailRule::Inherit, .evaluation = Evaluation::Certain },
        {
            .role = Role::ClosedItem,
            .tail = TailRule::Never,
            .evaluation = Evaluation::Certain,
            .unwind = UnwindRule::Cleanup,
        },
        {
            .role = Role::Branch,
            .tail = TailRule::Inherit,
            .evaluation = Evaluation::OneOf,
            .scope = ScopeRule::Close,
        },
        { .role = Role::Guard, .tail = TailRule::Never, .evaluation = Evaluation::Possible },
        { .role = Role::ShortCircuit, .tail = TailRule::Weaken, .evaluation = Evaluation::Possible },
        { .role = Role::ExitValue, .tail = TailRule::FromExit, .evaluation = Evaluation::Certain },
        {
            .role = Role::LoopBody,
            .tail = TailRule::Never,
            .evaluation = Evaluation::Possible,
            .loop = LoopRule::Enter,
            .scope = ScopeRule::Close,
        },
        {
            .role = Role::FunctionBody,
            .tail = TailRule::Always,
            .evaluation = Evaluation::Deferred,
            .loop = LoopRule::None,
            .unwind = UnwindRule::None,
            .scope = ScopeRule::Close,
        },
        {
            .role = Role::LazyBody,
            .tail = TailRule::Never,
            .evaluation = Evaluation::Deferred,
            .loop = LoopRule::None,
            .scope = ScopeRule::Close,
            .barrier = "a lazy",
        },
        {
            .role = Role::SeqBody,
            .tail = TailRule::Never,
            .evaluation = Evaluation::Deferred,
            .loop = LoopRule::None,
            .scope = ScopeRule::Close,
            .barrier = "a seq",
        },
        {
            .role = Role::TryBody,
            .tail = TailRule::Never,
            .evaluation = Evaluation::OneOf,
            .unwind = UnwindRule::Cleanup,
        },
        {
            .role = Role::ProtectedBody,
            .tail = TailRule::Never,
            .evaluation = Evaluation::OneOf,
            .unwind = UnwindRule::Cleanup,
        },
        {
            .role = Role::Finally,
            .tail = TailRule::Never,
            .evaluation = Evaluation::Certain,
            .loop = LoopRule::None,
            .barrier = "a finally part",
        },
    });
    static_assert(RoleRules.size() == std::to_underlying(Role::Finally) + 1);
    static_assert(std::ranges::is_sorted(RoleRules, {}, &RoleRule::role));

    /// Lists the children of an expression with their roles.
    struct SlotsOf
    {
        std::vector<ExprId> const& children;

        std::vector<Slot> operator()(auto const& /*node*/) const { return operands(children.size()); }

        std::vector<Slot> operator()(AndExpr const& /*node*/) const { return endingWith(Role::ShortCircuit); }

        std::vector<Slot> operator()(OrExpr const& /*node*/) const { return endingWith(Role::ShortCircuit); }

        std::vector<Slot> operator()(LambdaExpr const& /*node*/) const
        {
            return endingWith(Role::FunctionBody);
        }

        std::vector<Slot> operator()(LazyExpr const& /*node*/) const { return endingWith(Role::LazyBody); }

        std::vector<Slot> operator()(SeqExpr const& /*node*/) const { return endingWith(Role::SeqBody); }

        std::vector<Slot> operator()(WhileExpr const& /*node*/) const { return endingWith(Role::LoopBody); }

        std::vector<Slot> operator()(ForListExpr const& /*node*/) const { return endingWith(Role::LoopBody); }

        std::vector<Slot> operator()(ForSeqExpr const& /*node*/) const { return endingWith(Role::LoopBody); }

        std::vector<Slot> operator()(ForRangeExpr const& /*node*/) const
        {
            return endingWith(Role::LoopBody);
        }

        std::vector<Slot> operator()(ExitWithExpr const& node) const
        {
            return endingWith(node.target ? Role::Operand : Role::ExitValue);
        }

        std::vector<Slot> operator()(BlockExpr const& node) const
        {
            if (node.cleanup.empty())
                return endingWith(Role::Last);
            auto slots = operands(children.size());
            for (auto& slot: slots)
                slot.role = Role::ClosedItem;
            return slots;
        }

        std::vector<Slot> operator()(IfExpr const& /*node*/) const
        {
            return {
                { .expr = children[0], .role = Role::Operand },
                { .expr = children[1], .role = Role::Branch },
                { .expr = children[2], .role = Role::Branch },
            };
        }

        std::vector<Slot> operator()(MatchExpr const& node) const
        {
            return withArms(Role::Operand, node.arms);
        }

        std::vector<Slot> operator()(TryWithExpr const& node) const
        {
            return withArms(Role::TryBody, node.arms);
        }

        std::vector<Slot> operator()(TryFinallyExpr const& /*node*/) const
        {
            return {
                { .expr = children[0], .role = Role::ProtectedBody },
                { .expr = children[1], .role = Role::Finally },
            };
        }

      private:
        [[nodiscard]] std::vector<Slot> operands(std::size_t count) const
        {
            auto slots = std::vector<Slot> {};
            for (auto const child: children | std::views::take(count))
                slots.push_back({ .expr = child, .role = Role::Operand });
            return slots;
        }

        [[nodiscard]] std::vector<Slot> endingWith(Role role) const
        {
            auto slots = operands(children.size() - 1);
            slots.push_back({ .expr = children.back(), .role = role });
            return slots;
        }

        [[nodiscard]] std::vector<Slot> withArms(Role first, std::vector<Arm> const& arms) const
        {
            auto slots = std::vector<Slot> { { .expr = children[0], .role = first } };
            for (auto const& arm: arms)
            {
                if (arm.guard)
                    slots.push_back({ .expr = *arm.guard, .role = Role::Guard, .firstOf = &arm });
                slots.push_back(
                    { .expr = arm.body, .role = Role::Branch, .firstOf = arm.guard ? nullptr : &arm });
            }
            return slots;
        }
    };
} // namespace

RoleRule const& ruleOf(Role role) noexcept
{
    return RoleRules[std::to_underlying(role)];
}

std::vector<Slot> slotsOf(Expr const& expr)
{
    return std::visit(SlotsOf { expr.children }, expr.kind);
}

} // namespace endo::typedtree::validation
