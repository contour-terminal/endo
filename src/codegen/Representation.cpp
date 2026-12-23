// SPDX-License-Identifier: Apache-2.0
#include <core/Overloaded.hpp>

#include <algorithm>
#include <array>
#include <format>
#include <string>
#include <utility>
#include <variant>

#include <codegen/Lowering.hpp>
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
        { .primitive = Primitive::Str, .layout = Object, .number = {}, .runtimeType = "string" },
        { .primitive = Primitive::Unit, .layout = Nothing, .number = {}, .runtimeType = {} },
    });

    using Represented = std::expected<Representation, CompileError>;

    Represented ofPrimitive(ModuleContext& module, Primitive primitive)
    {
        auto const* const row = std::ranges::find(PrimitiveRows, primitive, &PrimitiveRow::primitive);
        if (row == PrimitiveRows.end())
            return notSupported(std::format("values of type {}", typedtree::primitiveInfo(primitive).name));
        return Representation {
            .layout = row->layout,
            .value = row->layout == Object ? refTo(module.runtimeType(row->runtimeType)) : row->number,
            .runtimeType = row->runtimeType,
        };
    }

    /// Turns the value on the stack into a GenericValue.
    void toGeneric(ModuleContext& module, FunctionBuilder& code, Representation const& from)
    {
        switch (from.layout)
        {
            case Nothing: code.emit(wasm::Opcode::GlobalGet, module.runtimeGlobal("unit")); break;
            case Unboxed: code.emit(wasm::Opcode::StructNew, module.runtimeType(from.runtimeType)); break;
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
            case Unboxed: {
                auto const box = module.runtimeType(to.runtimeType);
                code.emit(wasm::Opcode::RefCast, refTo(box));
                code.emit(wasm::Opcode::StructGet, box, 0);
                break;
            }
            case Object: code.emit(wasm::Opcode::RefCast, to.value); break;
            case Generic: break;
        }
    }
} // namespace

Represented representationOf(ModuleContext& module, typedtree::TypeId type)
{
    auto const unsupported = [](std::string_view kind) {
        return Represented { notSupported(std::format("values of type {}", kind)) };
    };
    return std::visit(
        core::Overloaded {
            [&](typedtree::PrimitiveType const& it) { return ofPrimitive(module, it.primitive); },
            [&](typedtree::TypeVariable const&) {
                return Represented { Representation {
                    .layout = Generic, .value = GenericValue, .runtimeType = {} } };
            },
            [&](typedtree::FunctionType const&) { return unsupported("fun"); },
            [&](typedtree::ListType const&) { return unsupported("list"); },
            [&](typedtree::OptionType const&) { return unsupported("option"); },
            [&](typedtree::ResultType const&) { return unsupported("result"); },
            [&](typedtree::TupleType const&) { return unsupported("tuple"); },
            [&](typedtree::RefType const&) { return unsupported("ref"); },
            [&](typedtree::LazyType const&) { return unsupported("lazy"); },
            [&](typedtree::SeqType const&) { return unsupported("seq"); },
            [&](typedtree::NamedType const& it) { return unsupported(it.name); },
        },
        module.tree().types()[type]);
}

void changeRepresentation(ModuleContext& module,
                          FunctionBuilder& code,
                          Representation const& from,
                          Representation const& to)
{
    if (from == to)
        return;
    if (from.layout != Generic && to.layout != Generic)
        throw BuilderMisuse { "a value was to become one of another type" };
    toGeneric(module, code, from);
    fromGeneric(module, code, to);
}

} // namespace endo::codegen
