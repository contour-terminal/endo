// SPDX-License-Identifier: Apache-2.0
#include <array>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <codegen/Lowering.hpp>
#include <codegen/Objects.hpp>
#include <runtime/RuntimeModule.hpp>

/// @file LoweringPrompt.cpp
/// The built-ins of the prompt. Only the shell knows the properties, and it does not know the values of
/// programs, so each value crosses by the type that the call has.

namespace endo::codegen
{

using namespace typedtree;
using enum wasm::Opcode;
using runtime::PropertyNumber;

namespace
{
    constexpr auto AnyArray = wasm::ValueType { .kind = wasm::ValueKind::Ref,
                                                .nullable = wasm::Nullable::No,
                                                .heap = { .kind = wasm::AbstractHeapType::Array } };

    /// How the values of a property cross.
    struct Crossing
    {
        std::optional<PropertyNumber> number; ///< As a number of this kind; nothing for a `str`.
        std::vector<ObjectForm> cases;        ///< The cases of a union, by their number; else empty.
    };

    /// How the values of the type @p id cross; or the error that no property has such a type.
    std::expected<Crossing, CompileError> crossingOf(Lowering& lowering, TypeId id)
    {
        auto& module = lowering.module();
        auto const& tree = module.tree();
        auto const& type = tree.types()[id];
        if (auto const* const primitive = std::get_if<PrimitiveType>(&type))
        {
            if (primitive->primitive == Primitive::Str)
                return Crossing {};
            if (primitive->primitive == Primitive::Bool)
                return Crossing { .number = PropertyNumber::Bool, .cases = {} };
            if (primitive->primitive == Primitive::I64)
                return Crossing { .number = PropertyNumber::Integer, .cases = {} };
        }
        if (auto const* const named = std::get_if<NamedType>(&type))
            if (auto const* const declared = tree.findTypeDecl(named->module, named->name);
                declared != nullptr && std::holds_alternative<UnionDecl>(declared->definition))
            {
                auto cases = formsOf(module, id);
                if (std::ranges::all_of(cases, [](auto const& it) { return it.fieldNames.empty(); }))
                    return Crossing { .number = PropertyNumber::Case, .cases = std::move(cases) };
            }
        return notSupported("a property of the shell with a type other than bool, i64, str or a union "
                            "whose cases have no fields");
    }

    void callHost(Lowering& lowering, std::string_view name, wasm::FuncType const& type)
    {
        lowering.call(lowering.module().hostFunction(name, type));
    }

    Lowered lowerLastExitCode(Lowering& lowering, Expr const& /*expr*/)
    {
        callHost(lowering, "prompt_last_exit_code", { .params = {}, .results = { wasm::I64 } });
        return {};
    }

    Lowered lowerSet(Lowering& lowering, Expr const& expr)
    {
        auto const crossing = crossingOf(lowering, lowering.expr(expr.children[1]).type);
        if (!crossing)
            return std::unexpected { crossing.error() };
        auto& code = lowering.code();
        if (auto lowered = lowering.lower(expr.children[0]); !lowered)
            return lowered;
        if (crossing->number)
            code.constI32(std::to_underlying(*crossing->number));
        return lowering.lower(expr.children[1]).transform([&] {
            if (!crossing->number)
            {
                callHost(lowering, "prompt_set_text", { .params = { AnyArray, AnyArray }, .results = {} });
                return;
            }
            if (*crossing->number == PropertyNumber::Case)
                readCaseNumber(lowering.module(), code);
            if (*crossing->number != PropertyNumber::Integer)
                code.emit(I64ExtendI32U);
            callHost(lowering,
                     "prompt_set_number",
                     { .params = { AnyArray, wasm::I32, wasm::I64 }, .results = {} });
        });
    }

    /// Replaces the number of a case on the stack, an `i64`, with the case. A number that the union does not
    /// have is a mistake of the shell and ends the program with a trap.
    Lowered pushCase(Lowering& lowering, std::span<ObjectForm const> cases)
    {
        auto& code = lowering.code();
        auto const type = refTo(cases.front().layout.type);
        auto const number = code.temporary(wasm::I64);
        code.emit(LocalSet, number);
        return code.block(type, [&](Label found) -> Lowered {
            for (auto const& it: cases)
            {
                auto const constant = lowering.module().objects().constant(it);
                if (!constant)
                    return std::unexpected { constant.error() };
                code.emit(LocalGet, number);
                code.constI64(int64_t { it.caseNumber });
                code.emit(I64Eq);
                code.ifThen([&] {
                    code.emit(GlobalGet, *constant);
                    code.branch(found);
                });
            }
            code.emit(Unreachable);
            return {};
        });
    }

    Lowered lowerGet(Lowering& lowering, Expr const& expr)
    {
        auto const crossing = crossingOf(lowering, expr.type);
        if (!crossing)
            return std::unexpected { crossing.error() };
        auto& code = lowering.code();
        if (auto lowered = lowering.lower(expr.children[0]); !lowered)
            return lowered;
        if (!crossing->number)
        {
            callHost(lowering, "prompt_get_text", { .params = { AnyArray }, .results = { AnyArray } });
            code.emit(RefCast, refTo(lowering.module().runtimeType("string")));
            return {};
        }
        code.constI32(std::to_underlying(*crossing->number));
        callHost(
            lowering, "prompt_get_number", { .params = { AnyArray, wasm::I32 }, .results = { wasm::I64 } });
        if (*crossing->number == PropertyNumber::Case)
            return pushCase(lowering, crossing->cases);
        if (*crossing->number == PropertyNumber::Bool)
            code.emit(I32WrapI64);
        return {};
    }

    constexpr auto BuiltinRules = std::to_array<BuiltinRule>({
        { .name = "Prompt.get", .lower = lowerGet },
        { .name = "Prompt.lastExitCode", .lower = lowerLastExitCode },
        { .name = "Prompt.set", .lower = lowerSet },
    });
} // namespace

std::span<BuiltinRule const> promptBuiltins() noexcept
{
    return BuiltinRules;
}

} // namespace endo::codegen
