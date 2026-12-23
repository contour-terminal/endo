// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string>

#include <frontend/syntax/Syntax.hpp>

namespace endo::frontend::syntax
{

/// Writes a file in a compact form for tests: every node with children in parentheses, its operator
/// or kind first, as in `(+ a (* b c))`. Parentheses of the source are not shown, and neither is
/// whether a block was written with braces.
/// @param file The file.
/// @return One line for each statement at the top level, without a line break at the end.
[[nodiscard]] std::string print(File const& file);

} // namespace endo::frontend::syntax
