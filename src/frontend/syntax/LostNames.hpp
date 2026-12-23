// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string>
#include <string_view>
#include <type_traits>
#include <variant>
#include <vector>

#include <frontend/syntax/Syntax.hpp>

namespace endo::frontend::syntax
{

/// Calls a function for each NamePattern in a pattern, in source order.
template <typename Visit>
void forEachName(Pattern const& pattern, Visit const& visit)
{
    if (std::holds_alternative<NamePattern>(pattern.node))
        visit(pattern);
    forEachChild(pattern, [&](auto const& child) {
        if constexpr (std::is_same_v<std::remove_cvref_t<decltype(child)>, Pattern>)
            forEachName(child, visit);
    });
}

/// @param statement A statement that an ErrorStmt replaces.
/// @return The names that it defines for the statements behind it.
[[nodiscard]] std::vector<std::string> namesDefinedBy(Stmt::Node const& statement);

/// Guesses what a text defines that the parser skipped because of an error in front of it, so that the uses
/// of these names are no further errors.
/// @param text The text behind the error, up to the next statement that is read.
/// @return The names: on the first line all in front of a `=`, and everywhere those behind `let`, `and`,
///         `type` and `module`, and capitalized ones behind a `|`, or behind a `=` if a `|` follows. They are
///         sorted, and each is there once.
[[nodiscard]] std::vector<std::string> namesDefinedIn(std::string_view text);

} // namespace endo::frontend::syntax
