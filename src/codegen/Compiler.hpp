// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <expected>

#include <codegen/CompiledModule.hpp>
#include <typedtree/Tree.hpp>

namespace endo::codegen
{

/// Compiles one tree into a module that exports its top-level statements as `main`.
///
/// A tree in which typedtree::validate() finds an error is refused with the first one. A mistake of the
/// compiler itself gives an error that says so; nothing but std::bad_alloc is thrown.
/// @param tree The tree.
/// @param proofs Which of its marks are proven. The checks of all others are kept.
/// @return The module; or why the tree cannot be compiled.
[[nodiscard]] std::expected<CompiledModule, CompileError> compile(typedtree::Tree const& tree,
                                                                  typedtree::ProofTable const& proofs);

} // namespace endo::codegen
