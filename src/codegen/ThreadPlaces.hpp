// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <optional>
#include <set>
#include <utility>
#include <vector>

#include <codegen/Lowering.hpp>
#include <typedtree/Tree.hpp>

/// @file ThreadPlaces.hpp
/// Functions that go to other threads, with both kinds of memory.

namespace endo::codegen
{

/// What a function uses from outside.
struct Used
{
    /// The locals of the function around it, with their types.
    std::vector<std::pair<typedtree::LocalId, typedtree::TypeId>> locals;
    /// The values of the top level, also those that other functions use.
    std::set<typedtree::BindingId> values;
};

/// Finds what a function uses from outside.
/// @param function A `fun`, or the name of a function.
[[nodiscard]] Used usedFrom(typedtree::Tree const& tree, typedtree::Expr const& function);

/// Writes a call that runs functions on other threads, or of a lock, with counted values: see
/// countedThreads.wat.
/// @param expr A call of a built-in.
/// @return Nothing if it is another call; else whether it can be compiled.
[[nodiscard]] std::optional<Lowered> lowerCountedThreads(Lowering& lowering, typedtree::Expr const& expr);

} // namespace endo::codegen
