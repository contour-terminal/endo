// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string_view>

#include <codegen/Lowering.hpp>

/// @file CountedValues.hpp
/// How generated code makes, reads and releases the objects of heap.wat. What is not supported yet throws a
/// NotCountedYet.

namespace endo::codegen
{

/// Where the first slot of an object is, see heap.wat.
inline constexpr auto FirstSlot = uint32_t { 8 };
/// How many slots of a value are in its object. If it has more, the next slot has an object with the others,
/// and so on. The heap knows of 16 slots whether they hold values.
inline constexpr auto DirectSlots = std::size_t { 15 };
/// Smaller values are constants without an object.
inline constexpr auto FirstAddress = uint32_t { 256 };
/// The parts of a cell of a list.
inline constexpr auto HeadSlot = std::size_t { 0 };
inline constexpr auto TailSlot = std::size_t { 1 };

/// @param runtimeType A Representation::runtimeType.
/// @return Whether it is one of the layout Counted.
[[nodiscard]] constexpr bool isCountedType(std::string_view runtimeType) noexcept
{
    return runtimeType == CountedType || runtimeType == CountedText || runtimeType == CountedBigint;
}

inline constexpr auto CountedRepresentation =
    Representation { .layout = Layout::Counted, .value = wasm::I32, .runtimeType = CountedType };

/// @return How the values of a type look.
[[nodiscard]] Representation representationFor(Lowering& lowering, typedtree::TypeId type);

/// @return How the value of an expression looks.
[[nodiscard]] Representation representationOfExpr(Lowering& lowering, typedtree::ExprId id);

/// Whether a function of the heap returns something.
enum class HeapResult : uint8_t
{
    Nothing, ///< It does not.
    Object,  ///< A new object, or 0.
};

/// Calls a function of heap.wat, whose argument is on the stack.
void callHeap(Lowering& lowering, std::string_view name, HeapResult result);

/// @return Whether values that look like this can have users to count.
[[nodiscard]] bool canHaveUsers(Representation const& representation);

/// Takes a user from a value, which ends with its last one. Does nothing for one without users.
/// @param representation How it looks.
/// @param value Where it is.
void release(Lowering& lowering, Representation const& representation, Local value);

/// Gives a value another user.
/// @param representation How it looks.
/// @param value Where it is.
void keep(Lowering& lowering, Representation const& representation, Local value);

/// The same for one that is certainly in linear memory.
void release(Lowering& lowering, Local value);

/// The same for one that is certainly in linear memory.
void keep(Lowering& lowering, Local value);

/// Calls keep() or release() for the value of a local of the source.
template <typename Change>
void changeUsers(Lowering& lowering, typedtree::LocalId local, Change const& change)
{
    auto const& storage = lowering.storageOf(local);
    auto const& representation = storage.representation();
    if (!canHaveUsers(representation))
        return;
    auto const value = lowering.code().temporary(representation.value);
    storage.read(lowering.code());
    lowering.code().emit(wasm::Opcode::LocalSet, value);
    change(representation, value);
}

/// Takes a user from the value of a local of the source.
void releaseLocal(Lowering& lowering, typedtree::LocalId local);

/// Reads or writes a slot, whose object is on the stack, for a write with the value behind it.
void accessSlot(Lowering& lowering, wasm::Opcode opcode, std::size_t slot);

/// Replaces the object on the stack with the value of a slot, which gets no other user.
/// @param value How the value looks.
void loadSlot(Lowering& lowering, Representation const& value, std::size_t slot);

/// Pushes the number of some code in the table of counted.wat, which it gets at its first use.
void pushNumberOf(Lowering& lowering, FunctionRef function);

/// Stores the value on the stack into a slot of the object below it. What was there before gets no end.
/// @param value How the value looks.
void storeSlot(Lowering& lowering, Representation const& value, std::size_t slot);

/// How many arguments one call can give a function value, see "Calls of function values" in counted.wat. With
/// more, there are several calls.
inline constexpr auto MostArguments = std::size_t { 12 };

/// An argument of a function value.
struct SlotArgument
{
    SlotArgument(Representation const& how, Local where): representation { how }, slot { where } {}

    Representation representation; ///< How it looked before it became a slot.
    Local slot;                    ///< Where it is, as a slot.
};

/// Calls a function value, which can take another number of arguments than it gets. Pushes the result as a
/// slot.
/// @param function Where it is. The call takes it over, and the arguments.
/// @param arguments One or more.
/// @param position Whether the call is the last thing that the function does, and gives what it returns.
void callFunctionValue(Lowering& lowering,
                       Local function,
                       std::span<SlotArgument const> arguments,
                       typedtree::CallPosition position);

/// What the heap has to know about a new object.
enum class ObjectKind : uint8_t
{
    Usual,
    Cell, ///< Its one slot changes, and its value could lead back to it. The heap looks for such circles.
};

/// Pushes a new object.
/// @param number Its number, such as that of a case.
/// @param values How its slots look. A slot can be Nothing, and then holds anything.
/// @param pushValue Pushes the value of a slot, which the object takes over.
/// @param kind As it says.
void pushObject(Lowering& lowering,
                std::size_t number,
                std::span<Representation const> values,
                std::function<void(std::size_t)> const& pushValue,
                ObjectKind kind = ObjectKind::Usual);

} // namespace endo::codegen
