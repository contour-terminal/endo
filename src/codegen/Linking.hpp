// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <string_view>

#include <codegen/Builtins.hpp>
#include <codegen/CompiledModule.hpp>
#include <codegen/Lowering.hpp>
#include <typedtree/Tree.hpp>

/// @file Linking.hpp
/// How modules use the functions and values of each other.
///
/// A module exports the top-level bindings that typedtree::exportNamesOf() lists. A value is a global, as
/// LocalStorage has it, which the module may still change. A function is exported three times:
///
/// - with its typed result, under its name, for every call that is no tail call;
/// - with its result in generic form, for tail calls: WebAssembly allows them only between functions with the
///   same result type, and a function with a tail call of an import returns its result in generic form;
/// - as a function value, a constant global.
///
/// A function with a tail call that can lead anywhere is compiled in generic form, so the wrapper of its
/// typed result is never on the stack below such a call.

namespace endo::codegen
{

/// Exports a top-level binding for other modules.
/// @param module The module under construction, in which the binding is declared.
/// @param id The binding.
/// @param name What others import it as.
/// @return Nothing, or why it cannot be done.
[[nodiscard]] Lowered exportBinding(ModuleContext& module, typedtree::BindingId id, std::string_view name);

/// Imports a function to call it.
/// @param module The module under construction.
/// @param reference The function.
/// @param position Whether it is for a tail call; then the result is in generic form.
/// @return The function; or the error that a type is not supported yet.
[[nodiscard]] std::expected<CallTarget, CompileError> importFunction(ModuleContext& module,
                                                                     typedtree::ImportRef const& reference,
                                                                     typedtree::CallPosition position);

/// Imports a built-in function that is written in Endo, to call it.
/// @param module The module under construction.
/// @param builtin The function; its home is BuiltinHome::Library.
/// @param used What the tree says of it.
/// @param position Whether it is for a tail call; then the result is in generic form.
/// @return The function; or the error that a type is not supported yet.
[[nodiscard]] std::expected<CallTarget, CompileError> importFunction(ModuleContext& module,
                                                                     Builtin const& builtin,
                                                                     typedtree::UsedFunction const& used,
                                                                     typedtree::CallPosition position);

/// Imports a function as a value.
/// @param module The module under construction.
/// @param reference The function.
/// @return A constant global with the function value.
[[nodiscard]] GlobalRef importFunctionValue(ModuleContext& module, typedtree::ImportRef const& reference);

/// Imports a built-in function that is written in Endo, as a value.
/// @param module The module under construction.
/// @param builtin The function; its home is BuiltinHome::Library.
/// @return A constant global with the function value.
[[nodiscard]] GlobalRef importFunctionValue(ModuleContext& module, Builtin const& builtin);

/// Imports a value.
/// @param module The module under construction.
/// @param reference The value.
/// @return Where it lives; or the error that its type is not supported yet.
[[nodiscard]] std::expected<LocalStorage, CompileError> importValue(ModuleContext& module,
                                                                    typedtree::ImportRef const& reference);

} // namespace endo::codegen
