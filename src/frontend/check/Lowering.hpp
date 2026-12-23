// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <expected>
#include <optional>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/Inference.hpp>
#include <frontend/check/Library.hpp>
#include <typedtree/Tree.hpp>

namespace endo::frontend
{

/// Turns a checked file into the typed tree of docs/internals/typed-tree.md.
/// @param file A file without errors.
/// @param catalogue The built-in functions that the file was checked with.
/// @param imported The modules that the file imports.
/// @param diagnostics Receives an error with DiagnosticCause::NotSupported for each kind of construct that
///                    NotLowered.hpp lists, at its first place in the file, and an error for each mistake in
///                    the words of a command.
/// @return The tree; nothing if there is an error, or if finishTree() finds a mistake.
[[nodiscard]] std::optional<typedtree::Tree> lower(TypedFile const& file,
                                                   Catalogue const& catalogue,
                                                   ModuleExports const& imported,
                                                   Diagnostics& diagnostics);

/// The last step of the lowering: validates a tree and numbers its marks.
/// @param tree The tree.
/// @param diagnostics Receives an error if the tree breaks a rule. That is a mistake in the lowering, not in
///                    the program.
/// @return The tree; nothing if it breaks a rule.
[[nodiscard]] std::optional<typedtree::Tree> finishTree(typedtree::Tree tree, Diagnostics& diagnostics);

/// Lowers the built-in functions that are written in Endo.
/// @param library The checked library.
/// @return One tree for each file, in their order; or what is not supported yet in the first file that uses
///         such a thing.
[[nodiscard]] std::expected<std::vector<typedtree::Tree>, std::vector<Diagnostic>> lowerLibrary(
    CheckedLibrary const& library);

} // namespace endo::frontend
