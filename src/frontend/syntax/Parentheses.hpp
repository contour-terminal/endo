// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <variant>

#include <frontend/syntax/Syntax.hpp>

namespace endo::frontend::syntax
{

/// @param expr An expression.
/// @return It without the parentheses around it. Part of @p expr.
[[nodiscard]] inline Expr const& withoutParentheses(Expr const& expr)
{
    auto const* inner = &expr;
    while (auto const* const paren = std::get_if<Paren>(&inner->node))
        inner = paren->inner.get();
    return *inner;
}

} // namespace endo::frontend::syntax
