// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <map>
#include <set>
#include <vector>

#include <typedtree/Tree.hpp>

/// @file LastUses.hpp
/// Where a function is done with its values, for the engine that counts the users of each value; see
/// docs/superpowers/plans/2026-12-26-ownership-stage-e.md. Nothing else reads this yet.
///
/// The rule that everything here follows: **a local holds a value exactly while something behind can still
/// use it.** So its last use takes the value out, and where the paths of a function split, each path releases
/// at its start what only the others use. An assignment then never has an old value to release, and a `break`
/// or an early exit has only to release the operands that wait for the rest of an unfinished expression.
///
/// What a block closes at its end, and what a `finally` part uses, is in use until then on every way out,
/// also when a check fails. The cleanup of a block takes the value out of its local. If the `when` of a
/// cleanup is false, somebody else closes the value, and the block only releases it. A `finally` part leaves
/// a value in each local from outside that it reads or changes, and each way releases it behind the part if
/// nobody needs it there. What it only changes, as the calls with `mut` do, holds nothing until then.
///
/// A call of a function value, or of the body of a `lazy`, first gives each capture a user more and puts it
/// into a local, and then releases the function value. So the captures are like parameters, and nothing is
/// left to do behind a tail call.

namespace endo::codegen
{

/// What a use of a local does with its value.
enum class LocalUse : uint8_t
{
    Copies, ///< The value gets another user, and the local still holds it.
    Moves,  ///< The value leaves the local, which holds nothing afterwards.
    Itself, ///< Only of a capture: a recursive function that keeps itself, which does not count. Else it
            ///< never ended.
};

/// When a local lets go of its value.
enum class ValueEnd : uint8_t
{
    WithLastUse, ///< As soon as nobody needs it any more, so that a call can take it over and change it.
    /// Where its name ends, as a debugger wants to show it until then: no use moves it. The locals that a
    /// block closes are done as before. A tail call and every other exit end what they leave.
    WithItsName,
};

/// Locals in a fixed order, so that the generated code is always the same.
using Locals = std::set<typedtree::LocalId>;

/// What a sequence holds while it waits to go on.
struct HeldBySequence
{
    Locals locals;                           ///< The locals.
    std::vector<typedtree::ExprId> operands; ///< The operands computed so far, the first one first.
};

/// The answer for one function. An expression without an entry has nothing to do.
struct LastUses
{
    /// Of each `local`.
    std::map<typedtree::ExprId, LocalUse> uses;
    /// Of each `lambda` and `lazy`: how it gets its captures, in their order.
    std::map<typedtree::ExprId, std::vector<LocalUse>> captures;
    /// What to release before an expression that starts a path: a branch, an arm, its guard, or a body.
    /// Parameters and names of patterns that nobody uses are here, too.
    std::map<typedtree::ExprId, Locals> atStart;
    /// What to release where a path passes something by: an `and` or `or` whose right side is not needed, or
    /// a loop that has come to its end, but not by `break`.
    std::map<typedtree::ExprId, Locals> whenSkipped;
    /// What to release when a guard is false. Not in whenSkipped, since a guard can be an `and` itself.
    std::map<typedtree::ExprId, Locals> whenRefused;
    /// What to release once an expression is computed, with ValueEnd::WithItsName: the names of a block, or
    /// those that end with a body or an arm. Of the value of an `exitWith`, what the exit leaves.
    std::map<typedtree::ExprId, Locals> atEnd;
    /// What to release before a `break`, a `continue`, or a tail call, whose arguments are computed by then;
    /// as atEnd. If the code generator makes a usual call of a tail call, the function goes on behind it, and
    /// only atEnd counts.
    std::map<typedtree::ExprId, Locals> atExit;
    /// Each `assign` to a local that still holds its old value, which ends once the new one is computed; as
    /// atEnd.
    std::set<typedtree::ExprId> replacing;
    /// Each `let` and `assign` whose value nobody uses. It is released at once.
    std::set<typedtree::ExprId> unused;
    /// The names of each `letRec` that nobody uses. They are released at once.
    std::map<typedtree::ExprId, Locals> unusedFunctions;
    /// Of each `break`, `continue` and `exitWith`: the operands computed so far that it leaves behind, the
    /// first one first.
    std::map<typedtree::ExprId, std::vector<typedtree::ExprId>> leftBehind;
    /// Of each `break`, `continue` and `exitWith`: what to release after the `finally` part of each
    /// `tryFinally` that it passes. A part without an entry leaves nothing to release.
    std::map<typedtree::ExprId, std::map<typedtree::ExprId, Locals>> afterExit;
    /// Of each `tryFinally`: what to release after its `finally` part if its body came to its end.
    std::map<typedtree::ExprId, Locals> afterFinally;
    /// Of each `yield` and `yieldAll`: what a sequence holds that nobody goes on with. The sequence that a
    /// `yieldAll` goes through is held, too.
    std::map<typedtree::ExprId, HeldBySequence> whenAbandoned;
};

/// An expression of which this cannot tell yet when its values end.
struct UnsupportedForCounting
{
    typedtree::ExprId expr {}; ///< The expression.
};

/// Finds the last uses in a function.
/// @param tree Its tree.
/// @param body Its body.
/// @param params The locals that hold a value when it starts, and that it has to release.
/// @param lent The locals that somebody else keeps until it ends, such as the captures of a `seq`.
/// They are never moved nor released.
/// @param end When the locals let go of their values.
/// @return What to do where, also in the function values inside of it; or the first expression that is not
/// supported: a `letRec` of several functions, which keep each other.
[[nodiscard]] std::expected<LastUses, UnsupportedForCounting> findLastUses(
    typedtree::Tree const& tree,
    typedtree::ExprId body,
    Locals const& params,
    Locals const& lent = {},
    ValueEnd end = ValueEnd::WithLastUse);

} // namespace endo::codegen
