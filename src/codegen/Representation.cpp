// SPDX-License-Identifier: Apache-2.0
#include <core/Overloaded.hpp>

#include <algorithm>
#include <array>
#include <format>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <codegen/Counted.hpp>
#include <codegen/Lowering.hpp>
#include <codegen/Objects.hpp>
#include <codegen/Representation.hpp>

namespace endo::codegen
{

using typedtree::Primitive;

namespace
{
    /// How the values of a primitive type look.
    struct PrimitiveRow
    {
        Primitive primitive;          ///< The type.
        Layout layout;                ///< How they stand on the stack.
        wasm::ValueType number;       ///< The WebAssembly type if Unboxed.
        std::string_view runtimeType; ///< See Representation::runtimeType.
    };

    using enum Layout;

    /// A type that is not here is not supported yet.
    constexpr auto PrimitiveRows = std::to_array<PrimitiveRow>({
        { .primitive = Primitive::I8, .layout = Unboxed, .number = wasm::I32, .runtimeType = "box_i8" },
        { .primitive = Primitive::I16, .layout = Unboxed, .number = wasm::I32, .runtimeType = "box_i16" },
        { .primitive = Primitive::I32, .layout = Unboxed, .number = wasm::I32, .runtimeType = "box_i32" },
        { .primitive = Primitive::I64, .layout = Unboxed, .number = wasm::I64, .runtimeType = "box_i64" },
        { .primitive = Primitive::U8, .layout = Unboxed, .number = wasm::I32, .runtimeType = "box_u8" },
        { .primitive = Primitive::U16, .layout = Unboxed, .number = wasm::I32, .runtimeType = "box_u16" },
        { .primitive = Primitive::U32, .layout = Unboxed, .number = wasm::I32, .runtimeType = "box_u32" },
        { .primitive = Primitive::U64, .layout = Unboxed, .number = wasm::I64, .runtimeType = "box_u64" },
        { .primitive = Primitive::F32, .layout = Unboxed, .number = wasm::F32, .runtimeType = "box_f32" },
        { .primitive = Primitive::F64, .layout = Unboxed, .number = wasm::F64, .runtimeType = "box_f64" },
        { .primitive = Primitive::Bool, .layout = Unboxed, .number = wasm::I32, .runtimeType = "box_bool" },
        { .primitive = Primitive::BigInt, .layout = Object, .number = {}, .runtimeType = "bigint" },
        { .primitive = Primitive::Str, .layout = Object, .number = {}, .runtimeType = "string" },
        { .primitive = Primitive::Unit, .layout = Nothing, .number = {}, .runtimeType = {} },
    });

    using Represented = std::expected<Representation, CompileError>;

    Represented ofPrimitive(ModuleContext& module, Primitive primitive)
    {
        auto const rows = std::span { PrimitiveRows };
        auto const row = std::ranges::find(rows, primitive, &PrimitiveRow::primitive);
        if (row == rows.end())
            return notSupported(describeValues(typedtree::PrimitiveType { primitive }));
        if (primitive == Primitive::Str && module.isCounted())
            return Representation { .layout = Counted, .value = wasm::I32, .runtimeType = CountedText };
        if (primitive == Primitive::BigInt && module.isCounted())
            return Representation { .layout = Counted, .value = wasm::I32, .runtimeType = CountedBigint };
        return Representation {
            .layout = row->layout,
            .value = row->layout == Object ? refTo(module.runtimeType(row->runtimeType)) : row->number,
            .runtimeType = row->runtimeType,
        };
    }

    constexpr auto NoSlot = std::string_view { "not supported yet: such a value inside of another one" };

    /// Turns the value on the stack into the 8 bytes of a slot, as counted.wat describes them.
    void toSlot(FunctionBuilder& code, Representation const& from)
    {
        using enum wasm::Opcode;
        switch (from.layout)
        {
            case Nothing: code.constI64(0); return;
            case Slot: return;
            case Counted: code.emit(I64ExtendI32U); return;
            case Unboxed: break;
            case Object:
            case Generic: throw NotCountedYet { std::format("{}: {}", NoSlot, from.runtimeType) };
        }
        switch (from.value.kind)
        {
            case wasm::ValueKind::I32:
                code.emit(from.runtimeType.starts_with("box_i") ? I64ExtendI32S : I64ExtendI32U);
                return;
            case wasm::ValueKind::F32:
                code.emit(I32ReinterpretF32);
                code.emit(I64ExtendI32U);
                return;
            case wasm::ValueKind::F64: code.emit(I64ReinterpretF64); return;
            default: return;
        }
    }

    /// The reverse.
    void fromSlot(FunctionBuilder& code, Representation const& to)
    {
        using enum wasm::Opcode;
        switch (to.layout)
        {
            case Nothing: code.emit(Drop); return;
            case Slot: return;
            case Counted: code.emit(I32WrapI64); return;
            case Unboxed: break;
            case Object:
            case Generic: throw NotCountedYet { std::format("{}: {}", NoSlot, to.runtimeType) };
        }
        switch (to.value.kind)
        {
            case wasm::ValueKind::I32: code.emit(I32WrapI64); return;
            case wasm::ValueKind::F32:
                code.emit(I32WrapI64);
                code.emit(F32ReinterpretI32);
                return;
            case wasm::ValueKind::F64: code.emit(F64ReinterpretI64); return;
            default: return;
        }
    }

    /// Turns the counted value on the stack, which ends here, into one for the runtime of today.
    void toCollected(ModuleContext& module, FunctionBuilder& code, Representation const& from)
    {
        if (!isBytes(from))
            throw NotCountedYet { "not supported yet: a counted value in generic code" };
        auto const isText = from.runtimeType == CountedText;
        auto const type = refTo(module.runtimeType(isText ? "string" : "bigint"));
        code.emit(wasm::Opcode::Call,
                  module.countedFunction(isText ? "to_string" : "to_bigint",
                                         { .params = { wasm::I32 }, .results = { type } }));
    }

    /// The reverse, for a value in any form.
    void toCounted(ModuleContext& module, FunctionBuilder& code, Representation const& to)
    {
        if (!isBytes(to))
            throw NotCountedYet { "not supported yet: a counted value in generic code" };
        auto const isText = to.runtimeType == CountedText;
        auto const type = refTo(module.runtimeType(isText ? "string" : "bigint"));
        code.emit(wasm::Opcode::RefCast, type);
        code.emit(wasm::Opcode::Call,
                  module.countedFunction(isText ? "from_string" : "from_bigint",
                                         { .params = { type }, .results = { wasm::I32 } }));
    }

    /// Turns the value on the stack into a GenericValue.
    void toGeneric(ModuleContext& module, FunctionBuilder& code, Representation const& from)
    {
        switch (from.layout)
        {
            case Nothing: code.emit(wasm::Opcode::GlobalGet, module.runtimeGlobal("unit")); break;
            case Unboxed: code.emit(wasm::Opcode::StructNew, module.runtimeType(from.runtimeType)); break;
            case Counted: toCollected(module, code, from); break;
            case Slot: throw NotCountedYet { "not supported yet: a value of any type for the host" };
            case Object:
            case Generic: break;
        }
    }

    /// Turns the GenericValue on the stack into what @p to says.
    void fromGeneric(ModuleContext& module, FunctionBuilder& code, Representation const& to)
    {
        switch (to.layout)
        {
            case Nothing: code.emit(wasm::Opcode::Drop); break;
            case Counted: toCounted(module, code, to); break;
            case Slot: throw NotCountedYet { "not supported yet: a value of any type from the host" };
            case Unboxed: {
                auto const box = module.runtimeType(to.runtimeType);
                code.emit(wasm::Opcode::RefCast, refTo(box));
                code.emit(wasm::Opcode::StructGet, box, 0);
                break;
            }
            case Object:
                code.emit(to.value.nullable == wasm::Nullable::Yes ? wasm::Opcode::RefCastNull
                                                                   : wasm::Opcode::RefCast,
                          to.value);
                break;
            case Generic: break;
        }
    }

    /// Whether the values of a type are objects whose struct depends on their case.
    bool hasCases(ModuleContext& module, typedtree::Type const& type)
    {
        if (auto const* const named = std::get_if<typedtree::NamedType>(&type))
            return std::holds_alternative<typedtree::UnionDecl>(
                module.tree().findTypeDecl(named->module, named->name)->definition);
        return std::holds_alternative<typedtree::OptionType>(type)
               || std::holds_alternative<typedtree::ResultType>(type);
    }

    /// Whether the values of a type have no visible parts.
    bool isOpaque(ModuleContext& module, typedtree::Type const& type)
    {
        auto const* const named = std::get_if<typedtree::NamedType>(&type);
        return named != nullptr
               && std::holds_alternative<typedtree::OpaqueDecl>(
                   module.tree().findTypeDecl(named->module, named->name)->definition);
    }

    /// Whether the values of a type are objects that all have the same struct.
    bool hasOneStruct(ModuleContext& module, typedtree::Type const& type)
    {
        if (auto const* const named = std::get_if<typedtree::NamedType>(&type))
            return std::holds_alternative<typedtree::RecordDecl>(
                module.tree().findTypeDecl(named->module, named->name)->definition);
        return std::holds_alternative<typedtree::TupleType>(type);
    }
} // namespace

namespace
{
    /// How the values of a type look that is neither primitive nor a variable, if values are counted.
    Represented countedRepresentationOf(ModuleContext& module, typedtree::TypeId id)
    {
        auto const& types = module.tree().types();
        auto const& type = types[id];
        if (auto const* const named = std::get_if<typedtree::NamedType>(&type))
        {
            auto const* const declaration = module.tree().findTypeDecl(named->module, named->name);
            auto const isFunction = [&](typedtree::TypeId part) {
                return std::holds_alternative<typedtree::FunctionType>(types[part]);
            };
            // An object with its block, see countedBuffers.wat.
            if (named->module == BuiltinModule && named->name == "Buffer")
                return Representation { .layout = Counted, .value = wasm::I32, .runtimeType = CountedType };
            // The other types without visible parts have more than a number, or go to other threads.
            constexpr auto Numbers = std::array { "FileHandle", "Server", "Connection", "Lock", "Atomic" };
            if (named->module == BuiltinModule && std::ranges::contains(Numbers, named->name))
                return Representation { .layout = Unboxed, .value = wasm::I64, .runtimeType = HostNumber };
            if (declaration == nullptr
                || std::holds_alternative<typedtree::OpaqueDecl>(declaration->definition)
                || std::ranges::any_of(named->arguments, isFunction))
                return notSupported(describeValues(type));
        }
        if (std::holds_alternative<typedtree::NamedType>(type)
            || std::holds_alternative<typedtree::ListType>(type)
            || std::holds_alternative<typedtree::TupleType>(type) || hasCases(module, type))
            return Representation { .layout = Counted, .value = wasm::I32, .runtimeType = CountedType };
        // A function value is an object with the number of its code and what it keeps; see
        // LoweringCounted.cpp.
        // A `ref` is one with its content, and a `lazy` one with its state, its body and its value.
        // A `seq` is a function value, see CountedSequences.hpp.
        if (std::holds_alternative<typedtree::FunctionType>(type)
            || std::holds_alternative<typedtree::RefType>(type)
            || std::holds_alternative<typedtree::LazyType>(type)
            || std::holds_alternative<typedtree::SeqType>(type))
            return Representation { .layout = Counted, .value = wasm::I32, .runtimeType = CountedType };
        return notSupported(describeValues(type));
    }
} // namespace

wasm::FuncType slotSignature(std::size_t parameters)
{
    auto signature =
        wasm::FuncType { .params = std::vector(parameters + 1, wasm::I64), .results = { wasm::I64 } };
    signature.params.front() = wasm::I32;
    return signature;
}

std::size_t arityOf(typedtree::TypeTable const& types, typedtree::TypeId id)
{
    auto count = std::size_t { 0 };
    while (auto const* const function = std::get_if<typedtree::FunctionType>(&types[id]))
    {
        ++count;
        id = function->result;
    }
    return count;
}

std::string describeValues(typedtree::Type const& type)
{
    auto const ofType = [](std::string_view name) {
        return std::format("values of type {}", name);
    };
    return std::visit(
        core::Overloaded {
            [&](typedtree::PrimitiveType const& it) {
                return ofType(typedtree::primitiveInfo(it.primitive).name);
            },
            [&](typedtree::TypeVariable const&) { return std::string { "values of a type variable" }; },
            [&](typedtree::FunctionType const&) { return ofType("fun"); },
            [&](typedtree::ListType const&) { return ofType("list"); },
            [&](typedtree::OptionType const&) { return ofType("option"); },
            [&](typedtree::ResultType const&) { return ofType("result"); },
            [&](typedtree::TupleType const&) { return ofType("tuple"); },
            [&](typedtree::RefType const&) { return ofType("ref"); },
            [&](typedtree::LazyType const&) { return ofType("lazy"); },
            [&](typedtree::SeqType const&) { return ofType("seq"); },
            [&](typedtree::NamedType const& it) { return ofType(it.name); },
        },
        type);
}

Represented representationOf(ModuleContext& module, typedtree::TypeId id)
{
    auto const& type = module.tree().types()[id];
    if (auto const* const primitive = std::get_if<typedtree::PrimitiveType>(&type))
        return ofPrimitive(module, primitive->primitive);
    if (auto const* const variable = std::get_if<typedtree::TypeVariable>(&type))
    {
        auto representation = module.isCounted() ? SlotRepresentation : GenericRepresentation;
        representation.variable = variable->index;
        return representation;
    }
    if (module.isCounted())
        return countedRepresentationOf(module, id);
    if (std::holds_alternative<typedtree::FunctionType>(type))
        return Representation { .layout = Object,
                                .value = refTo(module.runtimeType("function")),
                                .runtimeType = "function" };
    if (std::holds_alternative<typedtree::RefType>(type))
        return Representation { .layout = Object,
                                .value = refTo(module.runtimeType("ref")),
                                .runtimeType = "ref" };
    if (std::holds_alternative<typedtree::LazyType>(type))
        return Representation { .layout = Object,
                                .value = refTo(module.runtimeType("lazy")),
                                .runtimeType = "lazy" };
    if (std::holds_alternative<typedtree::SeqType>(type))
        return Representation { .layout = Object,
                                .value = refTo(module.runtimeType("seq")),
                                .runtimeType = "seq" };
    if (std::holds_alternative<typedtree::ListType>(type))
        return Representation { .layout = Object,
                                .value = refOrNullTo(module.runtimeType("cell")),
                                .runtimeType = "cell" };
    if (isOpaque(module, type))
    {
        // The host makes a FileHandle, as an object with a number.
        auto const& opaque = std::get<typedtree::NamedType>(type).name;
        auto const* const name = opaque == "Buffer" || opaque == "Atomic" ? "growing" : "object_number";
        return Representation { .layout = Object,
                                .value = refTo(module.runtimeType(name)),
                                .runtimeType = name };
    }
    // Not by its forms: a union can have none, and this is asked for every expression.
    if (hasCases(module, type))
        return Representation { .layout = Object,
                                .value = refTo(module.runtimeType("object")),
                                .runtimeType = "object" };
    if (hasOneStruct(module, type))
        return Representation { .layout = Object,
                                .value = refTo(formsOf(module, id).front().layout.type),
                                .runtimeType = {} };
    return notSupported(describeValues(type));
}

BlockShape shapeOf(Representation const& representation) noexcept
{
    return representation.layout == Nothing ? BlockShape {} : BlockShape { representation.value };
}

void changeRepresentation(ModuleContext& module,
                          FunctionBuilder& code,
                          Representation const& from,
                          Representation const& to)
{
    if (from == to)
        return;
    if (to.layout == Slot)
    {
        toSlot(code, from);
        return;
    }
    if (from.layout == Slot)
    {
        fromSlot(code, to);
        return;
    }
    if (from.layout == Counted && to.layout == Object)
    {
        toCollected(module, code, from);
        return;
    }
    if (to.layout == Counted && from.layout == Object)
    {
        toCounted(module, code, to);
        return;
    }
    if (from.layout != Generic && to.layout != Generic)
        throw BuilderMisuse { "a value was to become one of another type" };
    toGeneric(module, code, from);
    fromGeneric(module, code, to);
}

} // namespace endo::codegen
