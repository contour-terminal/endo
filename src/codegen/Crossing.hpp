// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <codegen/Lowering.hpp>

/// @file Crossing.hpp
/// Where code with counted values meets code with collected ones.
///
/// The host and the runtime know only collected values. What they do is written as an island: its operands
/// are computed with counted values and then copied into collected ones, the code of today does its work, and
/// the result is copied back. That is right for every node that computes something from its operands, but
/// slow for large values, so what matters gets rules of its own in LoweringCounted.cpp.
///
/// A value whose type is not known crosses by functions that its description names. A function value, a `ref`
/// and a `lazy` cannot cross.

namespace endo::codegen
{

/// The functions that a description names for copies, see counted.wat.
struct CopyFunctions
{
    FunctionRef collect {}; ///< Gets a description and a slot, and gives a collected copy in generic form.
    FunctionRef count {};   ///< Gets a description and a collected value, and gives a slot.
};

/// Writes the functions for all types of one form, such as all lists.
/// @param module The module under construction, with counted values.
/// @param example One of the types.
/// @param parts How many parts it has. Its description says what they are.
[[nodiscard]] CopyFunctions copyFunctionsOf(ModuleContext& module,
                                            typedtree::TypeId example,
                                            std::size_t parts);

/// Writes a node as an island.
/// @param lowering The function under construction, with counted values.
/// @param expr The node.
/// @param rule Writes it with collected values.
[[nodiscard]] Lowered lowerAsIsland(Lowering& lowering, typedtree::Expr const& expr, LowerFunction rule);

/// Writes an operand of an island: with counted values, and then as a copy that is collected.
[[nodiscard]] Lowered lowerForIsland(Lowering& lowering, typedtree::ExprId id);

} // namespace endo::codegen
