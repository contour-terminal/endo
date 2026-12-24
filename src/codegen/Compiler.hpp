// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>

#include <codegen/CompiledModule.hpp>
#include <typedtree/Tree.hpp>

namespace endo::codegen
{

/// Where a program asks for Ctrl-C.
enum class InterruptChecks : uint8_t
{
    InLongRuns, ///< Now and then in what can run for long; see Countdown. Commands ask on their own.
    /// Also on each line, before each call and before a function returns, as long as
    /// DebugAccess::askEverywhere is set. For a debugger, whose user sees which line comes next: if the
    /// program is to end, nothing more of its source runs but cleanup.
    Everywhere,
};

/// Compiles one tree into a module that exports its top-level statements as `main`.
///
/// A tree in which typedtree::validate() finds an error is refused with the first one. A mistake of the
/// compiler itself gives an error that says so; nothing but std::bad_alloc is thrown.
/// @param tree The tree.
/// @param proofs Which of its marks are proven. The checks of all others are kept.
/// @param interrupts Where the module asks for Ctrl-C.
/// @return The module; or why the tree cannot be compiled.
[[nodiscard]] std::expected<CompiledModule, CompileError> compile(
    typedtree::Tree const& tree,
    typedtree::ProofTable const& proofs,
    InterruptChecks interrupts = InterruptChecks::InLongRuns);

/// Compiles a file of the library that is written in Endo, for programs that use its functions.
/// @param tree The tree of the file.
/// @param proofs Which of its marks are proven.
/// @return The module, with the name that libraryModuleOf() gives; or why the tree cannot be compiled.
[[nodiscard]] std::expected<CompiledModule, CompileError> compileLibrary(typedtree::Tree const& tree,
                                                                         typedtree::ProofTable const& proofs);

} // namespace endo::codegen
