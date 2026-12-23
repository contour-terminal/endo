// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <span>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/syntax/Syntax.hpp>

namespace endo::frontend
{

/// Reports each name that the parameters of one function, or one pattern, give twice. A `_` can repeat, and
/// so can a name in the alternatives of `a | b`.
/// @param statements Statements; everything below them is looked at, too.
/// @param diagnostics Receives the errors.
void reportRepeatedNames(std::span<syntax::StmtPtr const> statements, Diagnostics& diagnostics);

/// Reports each type variable that a declaration gives twice.
/// @param parameters What stands between `<` and `>`.
/// @param diagnostics Receives the errors.
void reportRepeatedTypeVariables(std::vector<syntax::TypeParameter> const& parameters,
                                 Diagnostics& diagnostics);

/// Reports each field, case and type variable that the declaration of a type gives twice.
/// @param type The declaration.
/// @param diagnostics Receives the errors.
void reportRepeatedParts(syntax::TypeDecl const& type, Diagnostics& diagnostics);

} // namespace endo::frontend
