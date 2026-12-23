// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <span>

#include <frontend/Diagnostic.hpp>
#include <frontend/syntax/Syntax.hpp>

namespace endo::frontend
{

/// Reports each name that the parameters of one function, or one pattern, give twice. A `_` can repeat, and
/// so can a name in the alternatives of `a | b`.
/// @param statements Statements; everything below them is looked at, too.
/// @param diagnostics Receives the errors.
void reportRepeatedNames(std::span<syntax::StmtPtr const> statements, Diagnostics& diagnostics);

} // namespace endo::frontend
