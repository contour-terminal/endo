// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <optional>
#include <string>
#include <vector>

#include <typedtree/Tree.hpp>

namespace endo::typedtree
{

/// One rule of docs/internals/typed-tree.md that a tree breaks.
struct ValidationError
{
    std::string message;         ///< What is wrong.
    std::optional<ExprId> where; ///< The expression it is wrong at; empty for a declaration.
};

/// Checks a tree against the rules of docs/internals/typed-tree.md that the tree alone can show.
///
/// Whether the arms of a `match` cover every case is not checked. Expressions that no function and no
/// statement contains are ignored. If ids or numbers of children are wrong, only those errors are reported,
/// because the other rules cannot be checked then.
///
/// @param tree The tree to check.
/// @return The rules it breaks; empty for a valid tree.
[[nodiscard]] std::vector<ValidationError> validate(Tree const& tree);

/// Tells which marks a node must carry. This is the only place that decides it.
/// @param tree The tree the node belongs to, or will belong to; its children and the called function must be
/// in it.
/// @param expr The node. Its own marks are not looked at.
/// @return The kinds of its marks, in the order in which the node must list them.
[[nodiscard]] std::vector<MarkKind> requiredMarks(Tree const& tree, Expr const& expr);

} // namespace endo::typedtree
