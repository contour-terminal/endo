// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <frontend/syntax/Syntax.hpp>

namespace endo::ide
{

/// Calls a function for a node and all below it, each in front of those in it.
/// @param node An Expr, Stmt, Pattern or TypeExpr.
/// @param visit Called with each of them.
template <typename Node, typename Visit>
void forEachNodeFrom(Node const& node, Visit const& visit)
{
    visit(node);
    frontend::syntax::forEachChild(node, [&](auto const& child) { forEachNodeFrom(child, visit); });
}

/// Calls a function for each node of a file, each in front of those in it.
/// @param file The file.
/// @param visit Called with an Expr, Stmt, Pattern or TypeExpr.
template <typename Visit>
void forEachNode(frontend::syntax::File const& file, Visit const& visit)
{
    for (auto const& statement: file.statements)
        forEachNodeFrom(*statement, visit);
}

} // namespace endo::ide
