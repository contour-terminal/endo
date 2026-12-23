// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <frontend/Diagnostic.hpp>
#include <frontend/check/Inference.hpp>
#include <frontend/check/Modules.hpp>

namespace endo::frontend
{

/// Checks that the arms of every `match` and `try … with` take all values, and that the patterns in
/// definitions, parameters and loops always fit. An arm that no value gets to is a warning.
///
/// What has an error in its patterns or no type is left out, since inference has reported that.
/// @param file The file with its types.
/// @param catalogue The built-in types.
/// @param imported The modules that the file imports.
/// @param diagnostics Receives the errors and warnings, in the order of their places.
void checkExhaustiveness(TypedFile const& file,
                         Catalogue const& catalogue,
                         ModuleExports const& imported,
                         Diagnostics& diagnostics);

} // namespace endo::frontend
