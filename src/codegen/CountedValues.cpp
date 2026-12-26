// SPDX-License-Identifier: Apache-2.0
#include <format>
#include <ranges>
#include <utility>

#include <codegen/Counted.hpp>
#include <codegen/CountedValues.hpp>
#include <codegen/TypeDescriptions.hpp>

namespace endo::codegen
{

using enum wasm::Opcode;

namespace
{
    /// Calls a function of the heap for a value, if that has users to count.
    void callForUsers(Lowering& lowering,
                      std::string_view name,
                      Representation const& representation,
                      Local value)
    {
        auto& code = lowering.code();
        if (representation.layout == Layout::Counted)
        {
            code.emit(LocalGet, value);
            callHeap(lowering, name, HeapResult::Nothing);
        }
        else if (representation.layout == Layout::Slot)
        {
            pushHasUsers(lowering, representation.variable);
            code.ifThen([&] {
                code.emit(LocalGet, value);
                code.emit(I32WrapI64);
                callHeap(lowering, name, HeapResult::Nothing);
            });
        }
    }

} // namespace

Representation representationFor(Lowering& lowering, typedtree::TypeId type)
{
    auto representation = representationOf(lowering.module(), type);
    if (!representation)
        throw NotCountedYet { representation.error().message };
    return *std::move(representation);
}

Representation representationOfExpr(Lowering& lowering, typedtree::ExprId id)
{
    return representationFor(lowering, lowering.expr(id).type);
}

void callHeap(Lowering& lowering, std::string_view name, HeapResult result)
{
    auto& builder = lowering.module().builder();
    auto type = wasm::FuncType { .params = { wasm::I32 }, .results = {} };
    if (result == HeapResult::Object)
        type.results.push_back(wasm::I32);
    lowering.code().emit(Call, builder.importFunction("heap", name, builder.internType(type)));
}

bool canHaveUsers(Representation const& representation)
{
    return representation.layout == Layout::Counted || representation.layout == Layout::Slot;
}

void release(Lowering& lowering, Representation const& representation, Local value)
{
    callForUsers(lowering, "release", representation, value);
}

void keep(Lowering& lowering, Representation const& representation, Local value)
{
    callForUsers(lowering, "keep", representation, value);
}

void release(Lowering& lowering, Local value)
{
    release(lowering, CountedRepresentation, value);
}

void keep(Lowering& lowering, Local value)
{
    keep(lowering, CountedRepresentation, value);
}

void releaseLocal(Lowering& lowering, typedtree::LocalId local)
{
    changeUsers(lowering, local, [&](Representation const& representation, Local value) {
        release(lowering, representation, value);
    });
}

namespace
{
    constexpr auto SlotSize = uint32_t { 8 };

    /// Replaces an object on the stack with the one that has a slot.
    /// @return The number of the slot in there.
    std::size_t findSlot(Lowering& lowering, std::size_t slot)
    {
        lowering.module().useHeap();
        for (; slot >= DirectSlots; slot -= DirectSlots)
            lowering.code().emitAccess(I32Load, FirstSlot + (static_cast<uint32_t>(DirectSlots) * SlotSize));
        return slot;
    }
} // namespace

void accessSlot(Lowering& lowering, wasm::Opcode opcode, std::size_t slot)
{
    if (slot >= DirectSlots)
        throw BuilderMisuse { "a slot in another object" };
    lowering.module().useHeap();
    lowering.code().emitAccess(opcode, FirstSlot + (static_cast<uint32_t>(slot) * SlotSize));
}

void loadSlot(Lowering& lowering, Representation const& value, std::size_t slot)
{
    auto& code = lowering.code();
    if (value.layout != Layout::Nothing)
        slot = findSlot(lowering, slot);
    switch (value.layout)
    {
        case Layout::Nothing: code.emit(Drop); return;
        case Layout::Counted: accessSlot(lowering, I32Load, slot); return;
        case Layout::Slot: accessSlot(lowering, I64Load, slot); return;
        case Layout::Unboxed: break;
        case Layout::Object:
        case Layout::Generic:
            throw NotCountedYet { std::format("not supported yet: a value like {} inside of another one",
                                              value.runtimeType) };
    }
    if (value.value.kind == wasm::ValueKind::I32 || value.value.kind == wasm::ValueKind::F32)
    {
        accessSlot(lowering, I32Load, slot);
        if (value.value.kind == wasm::ValueKind::F32)
            code.emit(F32ReinterpretI32);
        return;
    }
    accessSlot(lowering, I64Load, slot);
    if (value.value.kind == wasm::ValueKind::F64)
        code.emit(F64ReinterpretI64);
}

void pushNumberOf(Lowering& lowering, FunctionRef function)
{
    auto& code = lowering.code();
    auto& module = lowering.module();
    auto const global = module.functionGlobal("number", function);
    code.emit(GlobalGet, global);
    code.emit(I32Eqz);
    code.ifThen([&] {
        code.emit(RefFunc, function);
        code.emit(
            Call,
            module.countedFunction("register", { .params = { wasm::FuncRef }, .results = { wasm::I32 } }));
        code.emit(GlobalSet, global);
    });
    code.emit(GlobalGet, global);
}

void storeSlot(Lowering& lowering, Representation const& value, std::size_t slot)
{
    auto& code = lowering.code();
    if (slot >= DirectSlots)
    {
        auto const content = code.temporary(value.value);
        code.emit(LocalSet, content);
        slot = findSlot(lowering, slot);
        code.emit(LocalGet, content);
    }
    if (value.layout == Layout::Counted)
    {
        accessSlot(lowering, I32Store, slot);
        return;
    }
    changeRepresentation(lowering.module(), code, value, SlotRepresentation);
    accessSlot(lowering, I64Store, slot);
}

void callFunctionValue(Lowering& lowering,
                       Local function,
                       std::span<SlotArgument const> arguments,
                       typedtree::CallPosition position)
{
    auto& code = lowering.code();
    auto& module = lowering.module();
    if (arguments.size() > MostArguments)
    {
        // The first ones give a function value that takes the others.
        callFunctionValue(lowering, function, arguments.first(MostArguments), typedtree::CallPosition::Inner);
        changeRepresentation(module, code, SlotRepresentation, CountedRepresentation);
        auto const next = code.temporary(wasm::I32);
        code.emit(LocalSet, next);
        callFunctionValue(lowering, next, arguments.subspan(MostArguments), position);
        return;
    }
    auto const isTail = position == typedtree::CallPosition::Tail;
    auto const pushAll = [&] {
        code.emit(LocalGet, function);
        for (auto const& argument: arguments)
            code.emit(LocalGet, argument.slot);
    };
    module.useHeap();
    code.emit(LocalGet, function);
    code.emitAccess(I32Load, 4);
    code.constI32(24);
    code.emit(I32ShrU);
    code.constI32(static_cast<int32_t>(arguments.size()));
    code.emit(I32Eq);
    code.ifElse(
        isTail ? BlockShape {} : BlockShape { wasm::I64 },
        [&] {
            pushAll();
            code.emit(LocalGet, function);
            code.emitAccess(I32Load, FirstSlot);
            module.builder().importTable("counted", "functions");
            auto const signature = module.builder().internType(slotSignature(arguments.size()));
            if (isTail)
                lowering.countdown().leave([&] { code.emitCallOfTable(ReturnCallIndirect, signature); });
            else
                lowering.countdown().call([&] { code.emitCallOfTable(CallIndirect, signature); });
        },
        [&] {
            pushAll();
            auto constant = uint32_t { 0 };
            for (auto const index: std::views::iota(std::size_t { 0 }, arguments.size()))
                constant |= (arguments[index].representation.layout == Layout::Counted ? 1U : 0U) << index;
            code.constI32(static_cast<int32_t>(constant));
            for (auto const index: std::views::iota(std::size_t { 0 }, arguments.size()))
            {
                if (arguments[index].representation.layout != Layout::Slot)
                    continue;
                pushHasUsers(lowering, arguments[index].representation.variable);
                code.constI32(static_cast<int32_t>(index));
                code.emit(I32Shl);
                code.emit(I32Or);
            }
            auto signature = slotSignature(arguments.size());
            signature.params.push_back(wasm::I32);
            auto const apply = module.countedFunction(std::format("apply_{}", arguments.size()), signature);
            if (isTail)
                lowering.countdown().leave([&] { code.emit(ReturnCall, apply); });
            else
                lowering.countdown().call([&] { code.emit(Call, apply); });
        });
    if (isTail)
        code.emit(Unreachable);
}

namespace
{
    /// Pushes a new object that has all of its slots itself.
    void pushWhole(Lowering& lowering,
                   std::size_t number,
                   std::span<Representation const> values,
                   std::function<void(std::size_t)> const& pushValue,
                   ObjectKind kind)
    {
        auto info = static_cast<uint32_t>(values.size()) | (static_cast<uint32_t>(number) << 24);
        for (auto const slot: std::views::iota(std::size_t { 0 }, values.size()))
            info |= (values[slot].layout == Layout::Counted ? 0x100U : 0U) << slot;
        auto& code = lowering.code();
        auto const object = code.temporary(wasm::I32);
        code.constI32(static_cast<int32_t>(info));
        for (auto const slot: std::views::iota(std::size_t { 0 }, values.size()))
        {
            if (values[slot].layout != Layout::Slot)
                continue;
            pushHasUsers(lowering, values[slot].variable);
            code.constI32(static_cast<int32_t>(slot) + 8);
            code.emit(I32Shl);
            code.emit(I32Or);
        }
        callHeap(lowering, kind == ObjectKind::Cell ? "make_cell" : "make", HeapResult::Object);
        code.emit(LocalTee, object);
        code.emit(I32Eqz);
        code.ifThen([&] { code.emit(Unreachable); });
        for (auto const slot: std::views::iota(std::size_t { 0 }, values.size()))
        {
            if (values[slot].layout == Layout::Nothing)
                continue;
            code.emit(LocalGet, object);
            pushValue(slot);
            // Not storeSlot(), which would look for it in the next object.
            if (slot == DirectSlots)
                code.emitAccess(I32Store, FirstSlot + (static_cast<uint32_t>(slot) * SlotSize));
            else
                storeSlot(lowering, values[slot], slot);
        }
        code.emit(LocalGet, object);
    }
} // namespace

void pushObject(Lowering& lowering,
                std::size_t number,
                std::span<Representation const> values,
                std::function<void(std::size_t)> const& pushValue,
                ObjectKind kind)
{
    if (number >= UnsetCounted)
        throw NotCountedYet { "not supported yet: a type with so many cases" };
    if (values.size() > DirectSlots)
    {
        // The others are in an object of their own, which the last slot has.
        auto const direct = values.first(DirectSlots);
        auto slots = std::vector(direct.begin(), direct.end());
        slots.push_back(CountedRepresentation);
        // Made first, as an object holds anything until all of its slots are written.
        auto const rest = lowering.code().temporary(wasm::I32);
        pushObject(lowering, 0, values.subspan(DirectSlots), [&](std::size_t slot) {
            pushValue(DirectSlots + slot);
        });
        lowering.code().emit(LocalSet, rest);
        auto const pushSlot = [&](std::size_t slot) {
            if (slot < DirectSlots)
                pushValue(slot);
            else
                lowering.code().emit(LocalGet, rest);
        };
        pushWhole(lowering, number, slots, pushSlot, kind);
        return;
    }
    pushWhole(lowering, number, values, pushValue, kind);
}

} // namespace endo::codegen
