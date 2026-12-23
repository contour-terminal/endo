// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include <codegen/Bigints.hpp>
#include <codegen/Numbers.hpp>
#include <runtime/Bigint.hpp>

namespace endo::codegen
{

using namespace typedtree;
using enum wasm::Opcode;

namespace
{
    /// The fields of `$bigint` in runtime.wat.
    enum class BigintField : uint8_t
    {
        Negative = 0,
        Digits = 1,
    };

    /// The functions of runtime.wat, by ArithOp.
    constexpr auto Operations = std::array<std::string_view, 6> { "bigint_add", "bigint_sub", "bigint_mul",
                                                                  "bigint_div", "bigint_mod", "bigint_pow" };
    static_assert(std::to_underlying(ArithOp::Pow) + 1 == Operations.size());

    /// Writes the check of a mark that depends on the right operand, which stays on the stack.
    /// @param lowering The function under construction.
    /// @param expr The operation.
    /// @param kind The kind of the mark.
    /// @param pushCondition Pushes, for the operand in the local it gets, an `i32` that is not 0 if the check
    ///                      fails.
    template <typename Condition>
    void checkRight(Lowering& lowering, Expr const& expr, MarkKind kind, Condition const& pushCondition)
    {
        auto& code = lowering.code();
        auto const right = code.temporary(refTo(lowering.module().runtimeType("bigint")));
        code.emit(LocalSet, right);
        lowering.failIf(expr, kind, [&] { pushCondition(right); });
        code.emit(LocalGet, right);
    }

    /// Converts a number of a fixed size.
    void emitFromNumber(Lowering& lowering, Expr const& expr, Number const& from)
    {
        auto& code = lowering.code();
        auto& module = lowering.module();
        if (!from.isFloat())
        {
            auto const wide = from.machine == Machine::U64 ? Machine::U64 : Machine::I64;
            emitConversion(code, from.machine, wide);
            lowering.call(
                module.runtimeFunction(wide == Machine::U64 ? "bigint_from_u64" : "bigint_from_i64"));
            return;
        }
        emitConversion(code, from.machine, Machine::F64);
        auto const value = code.temporary(wasm::F64);
        code.emit(LocalSet, value);
        lowering.failIf(expr, MarkKind::Narrowing, [&] {
            // 0 for every finite number, else nan.
            code.emit(LocalGet, value);
            code.emit(LocalGet, value);
            code.emit(F64Sub);
            code.constF64(0);
            code.emit(F64Ne);
        });
        code.emit(LocalGet, value);
        lowering.call(module.runtimeFunction("bigint_from_f64"));
    }

    /// Converts to a number of a fixed size.
    void emitToNumber(Lowering& lowering, Expr const& expr, Number const& to)
    {
        auto& module = lowering.module();
        if (to.isFloat())
        {
            lowering.call(module.runtimeFunction(std::format("bigint_to_{}", to.name)));
            return;
        }
        auto const wide = to.machine == Machine::U64 ? Machine::U64 : Machine::I64;
        lowering.call(module.runtimeFunction(wide == Machine::U64 ? "bigint_to_u64" : "bigint_to_i64"));
        emitWideResult(lowering, expr, MarkKind::Narrowing, wide, to);
    }
} // namespace

bool isBigint(Lowering& lowering, TypeId type)
{
    return lowering.module().tree().types()[type] == Type { PrimitiveType { Primitive::BigInt } };
}

void emitBigintLiteral(Lowering& lowering, IntExpr const& literal)
{
    emitKeptLiteral(lowering, "bigint", literal.value, [&] {
        // Nobody can stop the compiler, but this takes long only for very long literals.
        auto const value = runtime::bigint::fromText(literal.value, runtime::bigint::StopQuestion {});
        if (!value)
            throw BuilderMisuse { std::format("{} is no literal of its type", literal.value) };
        // Data segments are little-endian.
        static_assert(std::endian::native == std::endian::little);
        auto const bytes = std::as_bytes(value->digits());
        auto data = std::string(bytes.size(), '\0');
        std::ranges::copy(bytes, std::as_writable_bytes(std::span { data }).begin());

        auto& code = lowering.code();
        auto& module = lowering.module();
        code.constI32(value->view().isNegative() ? 1 : 0);
        code.constI32(0);
        code.constI32(static_cast<int32_t>(value->digits().size()));
        code.emit(ArrayNewData, module.runtimeType("magnitude"), module.literalData(data));
        code.emit(StructNew, module.runtimeType("bigint"));
    });
}

void emitBigintArithmetic(Lowering& lowering, Expr const& expr, ArithOp op)
{
    auto& code = lowering.code();
    auto const type = lowering.module().runtimeType("bigint");
    if (op == ArithOp::Div || op == ArithOp::Mod)
        checkRight(lowering, expr, MarkKind::DivisionByZero, [&](Local right) {
            code.emit(LocalGet, right);
            code.emit(StructGet, type, std::to_underlying(BigintField::Digits));
            code.emit(ArrayLen);
            code.emit(I32Eqz);
        });
    else if (op == ArithOp::Pow)
        checkRight(lowering, expr, MarkKind::NegativeExponent, [&](Local right) {
            code.emit(LocalGet, right);
            code.emit(StructGet, type, std::to_underlying(BigintField::Negative));
        });
    auto const operations = std::span { Operations };
    lowering.call(lowering.module().runtimeFunction(operations[std::to_underlying(op)]));
}

void emitBigintNegation(Lowering& lowering)
{
    lowering.call(lowering.module().runtimeFunction("bigint_negate"));
}

void emitBigintMagnitude(Lowering& lowering)
{
    auto& code = lowering.code();
    auto const type = lowering.module().runtimeType("bigint");
    auto const value = code.temporary(refTo(type));
    code.emit(LocalSet, value);
    code.constI32(0);
    code.emit(LocalGet, value);
    code.emit(StructGet, type, std::to_underlying(BigintField::Digits));
    code.emit(StructNew, type);
}

void emitBigintComparison(Lowering& lowering, CompareOp op)
{
    // Less, equal or greater is told by a number below, equal to or above 0.
    lowering.call(lowering.module().runtimeFunction("compare_bigints"));
    lowering.code().constI32(0);
    lowering.code().emit(machineInfo(Machine::SmallSigned).comparison.at(std::to_underlying(op)));
}

Lowered emitBigintConversion(Lowering& lowering, Expr const& expr, TypeId from, TypeId to)
{
    if (from == to)
        return {};
    if (isBigint(lowering, to))
        return requireNumber(lowering, from).transform([&](Number const& number) {
            emitFromNumber(lowering, expr, number);
        });
    return requireNumber(lowering, to).transform([&](Number const& number) {
        emitToNumber(lowering, expr, number);
    });
}

} // namespace endo::codegen
