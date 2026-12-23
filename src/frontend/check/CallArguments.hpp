// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <variant>

#include <frontend/syntax/Syntax.hpp>

namespace endo::frontend
{

/// Tells which arguments a call has. A function that only has a `...rest` is called with `()` if the list is
/// empty, like every function without parameters. `f (())` has one argument.
/// @param call A call.
/// @param fixedArguments If a function with a `...rest` is called by its name: the number of parameters in
///                       front of it.
/// @return The arguments, without such a `()`.
[[nodiscard]] inline std::span<syntax::ExprPtr const> argumentsOf(syntax::Call const& call,
                                                                  std::optional<uint32_t> fixedArguments)
{
    auto const all = std::span { call.arguments };
    auto const isEmpty =
        fixedArguments == 0U && all.size() == 1 && std::holds_alternative<syntax::UnitLit>(all.front()->node);
    return isEmpty ? all.first(0) : all;
}

} // namespace endo::frontend
