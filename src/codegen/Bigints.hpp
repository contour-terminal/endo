// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <codegen/Lowering.hpp>
#include <typedtree/Tree.hpp>

/// @file Bigints.hpp
/// How generated code computes with `bigint`, the unlimited integer: with functions of the runtime module,
/// but for the checks of marks. The values are on the operand stack, and the result replaces them.

namespace endo::codegen
{

/// @param lowering The function under construction.
/// @param type A type of the tree.
/// @return Whether it is `bigint`.
[[nodiscard]] bool isBigint(Lowering& lowering, typedtree::TypeId type);

/// Pushes the value of a literal, which is made once and then kept.
/// @param lowering The function under construction.
/// @param literal The literal.
void emitBigintLiteral(Lowering& lowering, typedtree::IntExpr const& literal);

/// Writes an operation on two values.
/// @param lowering The function under construction.
/// @param expr The operation, for its marks.
/// @param op The operator.
void emitBigintArithmetic(Lowering& lowering, typedtree::Expr const& expr, typedtree::ArithOp op);

/// Negates a value.
/// @param lowering The function under construction.
void emitBigintNegation(Lowering& lowering);

/// Drops the sign of a value.
/// @param lowering The function under construction.
void emitBigintMagnitude(Lowering& lowering);

/// Compares two values.
/// @param lowering The function under construction.
/// @param op How to compare them.
void emitBigintComparison(Lowering& lowering, typedtree::CompareOp op);

/// Converts to or from `bigint`.
/// @param lowering The function under construction.
/// @param expr The conversion, for its mark.
/// @param from The type of the value, a number type.
/// @param to The type it is to have, a number type; at least one of the two is `bigint`.
/// @return Nothing, or why it cannot be compiled.
[[nodiscard]] Lowered emitBigintConversion(Lowering& lowering,
                                           typedtree::Expr const& expr,
                                           typedtree::TypeId from,
                                           typedtree::TypeId to);

} // namespace endo::codegen
