// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <frontend/Diagnostic.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/Inference.hpp>
#include <frontend/check/Modules.hpp>
#include <frontend/check/SessionPart.hpp>

namespace endo::frontend
{

/// Checks the rules of the strict language that are no matter of types alone: what must be used, closed or
/// written out, and what may stand where.
///
/// What has an error of inference is left out where the rule needs its type.
/// @param file The file with its types.
/// @param catalogue The built-in functions and types.
/// @param imported The modules that the file imports.
/// @param diagnostics Receives the errors, in the order of their places.
/// @param part What the file is if it is a part of a typed line, whose value is shown or decides; else null.
void checkRules(TypedFile const& file,
                Catalogue const& catalogue,
                ModuleExports const& imported,
                Diagnostics& diagnostics,
                SessionPart const* part = nullptr);

} // namespace endo::frontend
