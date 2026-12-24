// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/Inference.hpp>
#include <frontend/check/Library.hpp>
#include <frontend/check/Ownership.hpp>
#include <frontend/check/SessionPart.hpp>
#include <typedtree/Tree.hpp>

namespace endo::frontend
{

/// The name of the tree of a session file that is only checked. Whoever runs one gives each tree a name of
/// its own.
inline constexpr auto CheckedSession = std::string_view { "session:file" };

/// Whether the tree looks at what functions promise.
enum class Promises : std::uint8_t
{
    Checked, ///< Each `ensures` is computed behind the body, so nothing in that is a tail call.
    /// All are proven already, so the tree leaves them out, and the body is what it is without them.
    Proven,
};

/// Turns a checked file into the typed tree of docs/internals/typed-tree.md.
/// @param file A file without errors.
/// @param ownership Who finishes which value in it, as checkRules() found out.
/// @param catalogue The built-in functions that the file was checked with.
/// @param imported The modules that the file imports.
/// @param diagnostics Receives an error with DiagnosticCause::NotSupported for each kind of construct that
///                    NotLowered.hpp lists, at its first place in the file.
/// @param part The name of the tree of a session, and what it is as a part of a typed line. Null for every
///             other file.
/// @param moduleName The name of a module in the whole program, if its tree has to have it; empty for that of
///                   its file.
/// @param promises Whether the tree looks at what functions promise.
/// @return The tree; nothing if there is an error, or if finishTree() finds a mistake.
[[nodiscard]] std::optional<typedtree::Tree> lower(TypedFile const& file,
                                                   Ownership const& ownership,
                                                   Catalogue const& catalogue,
                                                   ModuleExports const& imported,
                                                   Diagnostics& diagnostics,
                                                   SessionPart const* part = nullptr,
                                                   std::string moduleName = {},
                                                   Promises promises = Promises::Checked);

/// The last step of the lowering: validates a tree and numbers its marks.
/// @param tree The tree.
/// @param diagnostics Receives an error if the tree breaks a rule. That is a mistake in the lowering, not in
///                    the program.
/// @return The tree; nothing if it breaks a rule.
[[nodiscard]] std::optional<typedtree::Tree> finishTree(typedtree::Tree tree, Diagnostics& diagnostics);

/// Lowers the built-in functions that are written in Endo.
/// @param library The checked library.
/// @param promises Whether the trees look at what functions promise. The build of endo proves that they keep
/// it,
///                 so only the tool that does this needs them.
/// @return One tree for each file, in their order; or what is not supported yet in the first file that uses
///         such a thing.
[[nodiscard]] std::expected<std::vector<typedtree::Tree>, std::vector<Diagnostic>> lowerLibrary(
    CheckedLibrary const& library, Promises promises = Promises::Proven);

} // namespace endo::frontend
