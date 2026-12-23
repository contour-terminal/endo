// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <string_view>
#include <vector>

#include <typedtree/Tree.hpp>

/// @file ValidatorRoles.hpp
/// What the place of an expression in its parent means for scopes, early exits and tail calls.
/// Not part of the interface of the library.

namespace endo::typedtree::validation
{

/// What a child is to its parent, as far as the rules about scopes, exits and tail calls go.
enum class Role : uint8_t
{
    Operand,       ///< Evaluated once, with something left to do after it.
    Item,          ///< In a block that has nothing to close, but not last.
    Last,          ///< The value of the block.
    ClosedItem,    ///< In a block that has something to close.
    Branch,        ///< One of several children of which one is evaluated and is the value.
    Handler,       ///< The body of an arm of a `tryWith`.
    Guard,         ///< The guard of an arm.
    ShortCircuit,  ///< The right side of `and` or `or`.
    ExitValue,     ///< What leaves the function.
    LoopBody,      ///< The body of a loop.
    FunctionBody,  ///< The body of a lambda.
    LazyBody,      ///< The body of a `lazy`.
    SeqBody,       ///< The body of a `seq`.
    TryBody,       ///< The body of a `tryWith`.
    ProtectedBody, ///< The body of a `tryFinally`.
    Finally,       ///< The part of a `tryFinally` that always runs.
};

/// Whether a call at some place is a tail call.
enum class TailPosition : uint8_t
{
    Never,    ///< It must not be marked as one.
    Possible, ///< The interface does not say; both are accepted.
    Always,   ///< It must be marked as one.
};

/// How the tail position of a child follows from that of its parent.
enum class TailRule : uint8_t
{
    Never,
    Inherit,
    Weaken,   ///< Like the parent, but at most Possible.
    FromExit, ///< Possible unless the exit runs cleanup on its way.
    Always,
};

/// Whether and when a child is evaluated.
enum class Evaluation : uint8_t
{
    Certain,  ///< Whenever the parent completes.
    OneOf,    ///< One of the children with this value.
    Possible, ///< Perhaps, or several times.
    Deferred, ///< Later, by whoever uses the value.
};

/// What `break` and `continue` in a child refer to.
enum class LoopRule : uint8_t
{
    Keep,  ///< The loop around the parent.
    Enter, ///< The parent.
    None,  ///< Nothing.
};

/// Whether leaving a child early runs cleanup.
enum class UnwindRule : uint8_t
{
    Keep,
    Cleanup,
    None,
};

/// Whether the locals bound for a child are gone after it.
enum class ScopeRule : uint8_t
{
    Keep,
    Close,
};

/// Whether `yield` and `yieldAll` may stand in a child.
enum class YieldRule : uint8_t
{
    Forbid,
    Keep,  ///< If they may stand where the parent stands.
    Allow, ///< The child is the body of a `seq`.
};

/// What a role means.
struct RoleRule
{
    Role role {};
    TailRule tail {};
    Evaluation evaluation {};
    LoopRule loop = LoopRule::Keep;
    UnwindRule unwind = UnwindRule::Keep;
    ScopeRule scope = ScopeRule::Keep;
    YieldRule yield = YieldRule::Forbid;
    std::string_view barrier; ///< What an early exit must not leave; empty if it can.
};

/// @param role A role.
/// @return What it means.
[[nodiscard]] RoleRule const& ruleOf(Role role) noexcept;

/// A child in the order of evaluation, including the guards and bodies of arms.
struct Slot
{
    ExprId expr {};
    Role role {};
    Arm const* firstOf = nullptr; ///< The arm whose pattern is matched before this child.
};

/// Lists the children of an expression, including the guards and bodies of its arms.
/// @param expr The expression, with a valid number of children. The slots refer to its arms.
/// @return The children with their roles, in the order of evaluation.
[[nodiscard]] std::vector<Slot> slotsOf(Expr const& expr);

} // namespace endo::typedtree::validation
