// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <string>
#include <string_view>

#include <codegen/CompiledModule.hpp>
#include <codegen/FunctionBuilder.hpp>
#include <typedtree/Types.hpp>

namespace endo::codegen
{

class ModuleContext;

/// The type of a value in a generic position: `(ref null eq)`.
inline constexpr auto GenericValue = wasm::ValueType {
    .kind = wasm::ValueKind::Ref,
    .nullable = wasm::Nullable::Yes,
    .heap = { .kind = wasm::AbstractHeapType::Eq },
};

/// How the values of a type stand on the operand stack.
enum class Layout : uint8_t
{
    Nothing, ///< Not at all: `unit` has only one value. In a generic position that is the unit constant.
    Unboxed, ///< As a number. In a generic position it is in a box that tells its type.
    Object,  ///< As a reference to an object, which is the same in a generic position.
    Generic, ///< Of a type variable: as a GenericValue.
    Counted, ///< As the `i32` of a value in linear memory, see heap.wat.
    Slot,    ///< Of a type variable, if values are counted: the 8 bytes of a slot, see counted.wat.
};

/// How values of a type of the tree look in generated code.
struct Representation
{
    Layout layout = Layout::Nothing; ///< How they stand on the stack.
    wasm::ValueType value {};        ///< Their WebAssembly type; without meaning for Nothing.
    /// The type in runtime.wat of the box (Unboxed) or of the object (Object); else empty. A tuple or record
    /// has a struct that runtime.wat does not know.
    std::string_view runtimeType;

    uint32_t variable = 0; ///< Which type variable it is; only for Slot.

    /// Two that look the same are equal, whatever type variable they are of.
    bool operator==(Representation const& other) const noexcept
    {
        return layout == other.layout && value == other.value && runtimeType == other.runtimeType;
    }
};

/// How values of any type look in a generic position.
inline constexpr auto GenericRepresentation =
    Representation { .layout = Layout::Generic, .value = GenericValue, .runtimeType = {} };

/// How values of any type look where the type is not known, if values are counted.
inline constexpr auto SlotRepresentation =
    Representation { .layout = Layout::Slot, .value = wasm::I64, .runtimeType = {} };

/// The runtimeType of all representations with the layout Counted, which has no type in runtime.wat.
inline constexpr auto CountedType = std::string_view { "counted" };

/// The same of a text.
inline constexpr auto CountedText = std::string_view { "counted text" };

/// The same of a bigint.
inline constexpr auto CountedBigint = std::string_view { "counted bigint" };

/// @return Whether values that look like this are texts or bigints, which have functions of their own in
/// counted.wat to be copied into collected ones and back.
[[nodiscard]] constexpr bool isBytes(Representation const& representation) noexcept
{
    return representation.runtimeType == CountedText || representation.runtimeType == CountedBigint;
}

/// The runtimeType of a value that is only a number of the host, such as an open file, if values are counted.
inline constexpr auto HostNumber = std::string_view { "number of the host" };

/// What a global for one holds before it gets its value. The host counts from 0.
inline constexpr auto UnsetHostNumber = int64_t { -1 };

/// What a global with the layout Counted holds before it gets its value. The heap ignores it like every
/// constant, and no case has this number.
inline constexpr auto UnsetCounted = uint32_t { 255 };

/// Names the values of a type for messages.
/// @param type The type.
/// @return Such as "values of type list".
[[nodiscard]] std::string describeValues(typedtree::Type const& type);

/// Tells how values of a type look. This is the only place that decides it.
/// @param module The module under construction.
/// @param id The type, one of the tree's.
/// @return Their representation; or an error without a place if the type is not supported yet.
[[nodiscard]] std::expected<Representation, CompileError> representationOf(ModuleContext& module,
                                                                           typedtree::TypeId id);

/// The shape of a block that leaves a value.
/// @param representation How the value looks.
/// @return The shape.
[[nodiscard]] BlockShape shapeOf(Representation const& representation) noexcept;

/// The type of the code of a function value, if values are counted. It gets the function value, which ends
/// with the call, and then its arguments as slots, also for `unit`. It gives a slot.
/// @param parameters How many it takes.
/// @return The type.
[[nodiscard]] wasm::FuncType slotSignature(std::size_t parameters);

/// @param types The types.
/// @param id A function type.
/// @return How many arguments it takes until it gives something else than a function.
[[nodiscard]] std::size_t arityOf(typedtree::TypeTable const& types, typedtree::TypeId id);

/// Turns the value on the stack from one representation of its type into another. One of them has to be
/// Generic or Slot, or both the same, or one of them counted bytes, see isBytes(), and the other
/// the same as an object.
/// @param module The module under construction.
/// @param code The function under construction.
/// @param from How the value is.
/// @param to How it is to be.
void changeRepresentation(ModuleContext& module,
                          FunctionBuilder& code,
                          Representation const& from,
                          Representation const& to);

} // namespace endo::codegen
