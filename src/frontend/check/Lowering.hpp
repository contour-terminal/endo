// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <optional>

#include <frontend/Diagnostic.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/Inference.hpp>
#include <typedtree/Tree.hpp>

namespace endo::frontend
{

/// Turns a checked file into the typed tree of docs/internals/typed-tree.md.
/// @param file A file without errors.
/// @param catalogue The built-in functions that the file was checked with.
/// @param imported The modules that the file imports.
/// @param diagnostics Receives an error for each kind of construct that NotLowered.hpp lists, at its first
///                    place in the file.
/// @return The tree; nothing if the file uses such a construct.
[[nodiscard]] std::optional<typedtree::Tree> lower(TypedFile const& file,
                                                   Catalogue const& catalogue,
                                                   ModuleExports const& imported,
                                                   Diagnostics& diagnostics);

} // namespace endo::frontend
