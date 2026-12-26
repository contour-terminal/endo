// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

#include <codegen/Lowering.hpp>
#include <typedtree/Types.hpp>

/// @file TypeDescriptions.hpp
/// What generic code needs to know about the types of counted values: see "description" in counted.wat.
///
/// A function gets the descriptions of its type variables behind its parameters. Those of other types are
/// made by functions of the module, one for each form of a type, such as `list` or a declared type. They get
/// the descriptions of its type arguments, and give the same address for the same ones. A description without
/// variables is also kept in a global.

namespace endo::codegen
{

/// How many bytes are in front of a description, see counted.wat, and where in front of it something is.
inline constexpr auto DescriptionPrefix = uint32_t { 32 };
inline constexpr auto ElementsInFront = uint32_t { 12 };
inline constexpr auto CollectCodeInFront = uint32_t { 8 };
inline constexpr auto CountCodeInFront = uint32_t { 4 };

/// Pushes the address of the description of a type, an `i32`.
/// @param lowering The function under construction.
/// @param type The type. Its variables are those of the function.
void pushDescription(Lowering& lowering, typedtree::TypeId type);

/// Pushes the address of the description that the function has got for a type variable.
/// @param lowering The function under construction.
/// @param variable The number of the variable.
void pushDescriptionOf(Lowering& lowering, uint32_t variable);

/// Pushes how elements of a type are in a buffer, see slot 2 in countedBuffers.wat.
/// @param lowering The function under construction.
/// @param type The type of the elements.
void pushElements(Lowering& lowering, typedtree::TypeId type);

/// Pushes whether the values of a type variable have users to count, as an `i32`.
/// @param lowering The function under construction.
/// @param variable The number of the variable.
void pushHasUsers(Lowering& lowering, uint32_t variable);

} // namespace endo::codegen
