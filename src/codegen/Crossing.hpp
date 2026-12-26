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
/// A function value cannot cross, and neither can a value whose type is not known.

namespace endo::codegen
{

/// Writes a node as an island.
/// @param lowering The function under construction, with counted values.
/// @param expr The node.
/// @param rule Writes it with collected values.
[[nodiscard]] Lowered lowerAsIsland(Lowering& lowering, typedtree::Expr const& expr, LowerFunction rule);

/// Writes an operand of an island: with counted values, and then as a copy that is collected.
[[nodiscard]] Lowered lowerForIsland(Lowering& lowering, typedtree::ExprId id);

} // namespace endo::codegen
