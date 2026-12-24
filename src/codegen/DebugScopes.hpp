// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <map>
#include <optional>
#include <string>

#include <codegen/DebugTables.hpp>
#include <typedtree/Tree.hpp>

namespace endo::codegen
{

/// A local of the source, as far as the tree tells.
struct SourceLocal
{
    std::string name;               ///< Its name; empty if the checker has invented it.
    typedtree::TypeId type {};      ///< Its type.
    VariableKind kind {};           ///< What it is where it is bound: never Captured.
    typedtree::SourceRange visible; ///< Where its name can be used.
};

/// Finds the locals of a top-level function or of the top-level statements, with those of the lambdas inside.
/// @param tree The tree.
/// @param function The function; nothing for the statements.
/// @return Them, by their numbers.
[[nodiscard]] std::map<typedtree::LocalId, SourceLocal> localsOf(
    typedtree::Tree const& tree, std::optional<typedtree::BindingId> function);

} // namespace endo::codegen
