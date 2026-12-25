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

namespace endo::codegen
{

/// What a use of a local does with its value.
enum class LocalUse : uint8_t
{
    Copies, ///< The value gets another user, and the local still holds it.
    Moves,  ///< The value leaves the local, which holds nothing afterwards.
};

/// Locals in a fixed order, so that the generated code is always the same.
using Locals = std::set<typedtree::LocalId>;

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
    /// Each `let` and `assign` whose value nobody uses. It is released at once.
    std::set<typedtree::ExprId> unused;
    /// Of each `break`, `continue` and `exitWith`: the operands computed so far that it leaves behind, the
    /// first one first.
    std::map<typedtree::ExprId, std::vector<typedtree::ExprId>> leftBehind;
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
/// @param lent The locals that somebody else keeps until it ends, such as the captures of a function value.
/// They are never moved nor released.
/// @return What to do where, also in the function values inside of it; or the first expression that is not
/// supported: `letRec`, `seq`, `tryFinally`, `command`, and a block that closes something.
[[nodiscard]] std::expected<LastUses, UnsupportedForCounting> findLastUses(typedtree::Tree const& tree,
                                                                           typedtree::ExprId body,
                                                                           Locals const& params,
                                                                           Locals const& lent = {});

} // namespace endo::codegen
