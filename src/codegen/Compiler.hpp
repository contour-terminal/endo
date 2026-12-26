// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <string>
#include <string_view>

#include <codegen/CompiledModule.hpp>
#include <codegen/LastUses.hpp>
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

/// Where a program and its library keep their values.
enum class ValueMemory : uint8_t
{
    Collected, ///< In the memory that WebAssembly collects.
    Counted,   ///< In linear memory, with a count of their users; see Counted.hpp.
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

/// Whether the threads of a program share the memory of its counted values.
enum class MemorySharing : uint8_t
{
    Unshared, ///< They do not, as there is only one thread.
    Shared,   ///< They do.
};

/// How code with counted values is made.
struct CountedCode
{
    ValueEnd end = ValueEnd::WithLastUse;                     ///< When the locals let go of their values.
    InterruptChecks interrupts = InterruptChecks::InLongRuns; ///< Where the program asks for Ctrl-C.
    /// Whether threads share the memory of the values. All modules of a program have to agree, and those of
    /// the runtime, see endo_assemble_wat() in src/runtime/CMakeLists.txt. Not every browser has shared
    /// memory for every page.
    MemorySharing sharing = MemorySharing::Shared;
};

/// The same for a program whose values are counted, and not collected; see Counted.hpp. What it cannot do
/// gives an error of the kind CompileErrorKind::NotSupported.
/// @param tree The tree.
/// @param proofs Which of its marks are proven.
/// @param how How its code is made.
/// @return The module; or why the tree cannot be compiled.
[[nodiscard]] std::expected<CompiledModule, CompileError> compileCounted(typedtree::Tree const& tree,
                                                                         typedtree::ProofTable const& proofs,
                                                                         CountedCode const& how = {});

/// The name that compileQuestion() exports the function as. No name in the source has a `#`.
inline constexpr auto QuestionName = std::string_view { "#question" };

/// @param binding A top-level value.
/// @return What compileQuestion() exports it as.
[[nodiscard]] std::string questionValueName(typedtree::BindingId binding);

/// A module of which a debugger calls one function while the program is paused.
struct Question
{
    CompiledModule module;   ///< The module. Nobody runs its `main`.
    std::string runtimeType; ///< Of what the function returns, as DebugVariable::runtimeType.
    bool hasResult = false;  ///< Whether it returns a value; else it is a `unit`.
};

/// Compiles a tree so that a debugger can call a function of it, and set the top-level values that the
/// function uses. The function takes its parameters that are no `unit` one after the other.
/// @param tree The tree.
/// @param function A top-level function. If values are counted, it takes over its arguments, and the caller
/// owns
///                 the result.
/// @param memory Where the program keeps its values.
/// @return The module; or why the tree cannot be compiled.
[[nodiscard]] std::expected<Question, CompileError> compileQuestion(
    typedtree::Tree const& tree, typedtree::BindingId function, ValueMemory memory = ValueMemory::Collected);

/// Compiles a file of the library that is written in Endo, for programs that use its functions.
/// @param tree The tree of the file.
/// @param proofs Which of its marks are proven.
/// @param memory Where the programs that use it keep their values.
/// @param sharing As CountedCode::sharing.
/// @return The module, with the name that libraryModuleOf() gives; or why the tree cannot be compiled.
[[nodiscard]] std::expected<CompiledModule, CompileError> compileLibrary(
    typedtree::Tree const& tree,
    typedtree::ProofTable const& proofs,
    ValueMemory memory = ValueMemory::Collected,
    MemorySharing sharing = MemorySharing::Shared);

} // namespace endo::codegen
