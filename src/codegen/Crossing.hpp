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

/// What a function value of today does that calls one with counted values.
enum class Bridge : uint8_t
{
    Runtime,    ///< It copies the arguments and the result, for a function of the runtime.
    Thread,     ///< It gets a slot, whose value it owns, and gives one with a copy that the caller owns.
    Next,       ///< It gives an option with such a slot, for `Thread.serve`.
    LockRead,   ///< It gets a slot whose value the lock owns, and gives a slot.
    LockChange, ///< It gets a `ref` of today with such a slot, and puts another one there.
};

/// Pushes a function value of today that calls one with counted values.
/// @param type The type of the function.
/// @param function Where it is. It is lent.
void pushBridge(Lowering& lowering, typedtree::TypeId type, Local function, Bridge bridge);

/// Pushes a slot with a copy of a value that nobody else uses, see `copied` in counted.wat.
/// @param value Where it is, which is lent; nothing if it has no value.
void pushCopy(Lowering& lowering,
              typedtree::TypeId type,
              Representation const& representation,
              std::optional<Local> value);

/// Whether a value could hold a `ref`, directly or in what it is made of. If its type or a part of it is not
/// known, or is code that keeps something, it could. So the values in a `ref` of any other type never lead
/// back to it.
/// @param type The type of the value.
[[nodiscard]] bool canHoldCell(ModuleContext const& module, typedtree::TypeId type);

/// Refuses a type with a type variable of the function under construction: a description belongs to one
/// thread.
void requireClosed(Lowering& lowering, typedtree::TypeId type);

/// Replaces a counted value on the stack with a collected copy.
void replaceWithCollected(Lowering& lowering, typedtree::TypeId type);

/// Replaces a collected value on the stack, which looks as its type says, with a counted copy.
void replaceWithCounted(Lowering& lowering, typedtree::TypeId type);

/// Writes a node as an island.
/// @param lowering The function under construction, with counted values.
/// @param expr The node.
/// @param rule Writes it with collected values.
[[nodiscard]] Lowered lowerAsIsland(Lowering& lowering, typedtree::Expr const& expr, LowerFunction rule);

/// Writes an operand of an island: with counted values, and then as a copy that is collected.
[[nodiscard]] Lowered lowerForIsland(Lowering& lowering, typedtree::ExprId id);

} // namespace endo::codegen
