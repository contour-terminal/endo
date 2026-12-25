// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <format>
#include <limits>
#include <optional>
#include <utility>
#include <variant>

#include <codegen/Bigints.hpp>
#include <codegen/Lowering.hpp>
#include <codegen/Numbers.hpp>

namespace endo::codegen
{

using namespace typedtree;
using wasm::Opcode;

namespace
{
    using enum Opcode;

    /// Where a table has no instruction.
    constexpr auto None = std::optional<Opcode> {};

    /// The instruction that converts a number, by the Machine of its type and that of the new one; none if it
    /// stays as it is. A number that does not fit gives a wrong one or a trap.
    constexpr auto Conversions = std::array<std::array<std::optional<Opcode>, MachineCount>, MachineCount> { {
        { None, None, I64ExtendI32S, I64ExtendI32S, F32ConvertI32S, F64ConvertI32S },
        { None, None, I64ExtendI32U, I64ExtendI32U, F32ConvertI32U, F64ConvertI32U },
        { I32WrapI64, I32WrapI64, None, None, F32ConvertI64S, F64ConvertI64S },
        { I32WrapI64, I32WrapI64, None, None, F32ConvertI64U, F64ConvertI64U },
        { I32TruncF32S, I32TruncF32U, I64TruncF32S, I64TruncF32U, None, F64PromoteF32 },
        { I32TruncF64S, I32TruncF64U, I64TruncF64S, I64TruncF64U, F32DemoteF64, None },
    } };

    // ---- Pieces of code

    /// Pushes a float as a value of @p number.
    void pushFloat(FunctionBuilder& code, Number const& number, double value)
    {
        if (number.machine == Machine::F32)
            code.constF32(static_cast<float>(value));
        else
            code.constF64(value);
    }

    /// Replaces the signed `i64` on the stack by whether it is no value of the integer type @p number, which
    /// is not `u64`.
    void emitIsOutside(FunctionBuilder& code, Number const& number)
    {
        // Counted from the smallest value, everything outside is too large as an unsigned number.
        if (number.least != 0)
        {
            code.constI64(number.least);
            code.emit(I64Sub);
        }
        code.constI64(static_cast<int64_t>(number.most - static_cast<uint64_t>(number.least)));
        code.emit(I64GtU);
    }

    /// The two operands of an operation, taken from the stack.
    struct Operands
    {
        Operands(FunctionBuilder& code, wasm::ValueType type):
            left { code.temporary(type) }, right { code.temporary(type) }
        {
            code.emit(LocalSet, right);
            code.emit(LocalSet, left);
        }

        /// Pushes both.
        void push(FunctionBuilder& code) const
        {
            code.emit(LocalGet, left);
            code.emit(LocalGet, right);
        }

        Temporary left;
        Temporary right;
    };

    // ---- Literals

    /// Reads the digits of a literal, which the validator has checked.
    template <typename Integer>
    int64_t parsed(std::string_view digits)
    {
        auto value = Integer {};
        auto const [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), value);
        if (error != std::errc {} || end != digits.data() + digits.size())
            throw BuilderMisuse { std::format("{} is no literal of its type", digits) };
        return static_cast<int64_t>(value);
    }

    Lowered lowerInt(Lowering& lowering, Expr const& expr, IntExpr const& literal)
    {
        if (isBigint(lowering, expr.type))
        {
            emitBigintLiteral(lowering, literal);
            return {};
        }
        return requireNumber(lowering, expr.type).transform([&](Number const& number) {
            pushInteger(lowering.code(),
                        number,
                        number.isSigned() ? parsed<int64_t>(literal.value) : parsed<uint64_t>(literal.value));
        });
    }

    Lowered lowerFloat(Lowering& lowering, Expr const& expr, FloatExpr const& literal)
    {
        return requireNumber(lowering, expr.type).transform([&](Number const& number) {
            pushFloat(lowering.code(), number, literal.value);
        });
    }

    Lowered lowerBool(Lowering& lowering, Expr const& /*expr*/, BoolExpr const& literal)
    {
        lowering.code().constI32(literal.value ? 1 : 0);
        return {};
    }

    Lowered lowerUnit(Lowering& /*lowering*/, Expr const& /*expr*/, UnitExpr const& /*literal*/)
    {
        // Has no value on the stack.
        return {};
    }

    // ---- Arithmetic. The operands are on the stack, and the result replaces them.

    /// Floats: by an instruction, or by a host function where there is none.
    void emitFloatArithmetic(Lowering& lowering, Expr const& expr, Number const& number, ArithOp op)
    {
        auto const value = number.info().value;
        if (auto const opcode = number.info().arithmetic.at(std::to_underlying(op)))
            lowering.code().emit(*opcode);
        else
            lowering.call(lowering.module().hostFunction(
                std::format("{}_{}", op == ArithOp::Mod ? "mod" : "pow", number.name),
                { .params = { value, value }, .results = { value } }));
        // A literal can show that the result is always a number.
        auto const hasMark = std::ranges::any_of(expr.marks, [&](MarkId mark) {
            return lowering.module().tree().mark(mark).kind == MarkKind::NotANumber;
        });
        if (hasMark)
            emitNumberCheck(lowering, expr, number);
    }

    /// `add`, `sub` and `mul` of integers of at most 32 bits, checked: the exact result fits into 64 bits.
    void emitCheckedSmall(Lowering& lowering, Expr const& expr, Number const& number, ArithOp op)
    {
        auto& code = lowering.code();
        auto const result = code.temporary(wasm::I64);
        {
            auto const right = code.temporary(wasm::I32);
            code.emit(LocalSet, right);
            emitConversion(code, number.machine, Machine::I64);
            code.emit(LocalGet, right);
            emitConversion(code, number.machine, Machine::I64);
        }
        code.emit(machineInfo(Machine::I64).arithmetic.at(std::to_underlying(op)).value());
        code.emit(LocalSet, result);
        lowering.failIf(expr, MarkKind::Overflow, [&] {
            code.emit(LocalGet, result);
            emitIsOutside(code, number);
        });
        code.emit(LocalGet, result);
        emitConversion(code, Machine::I64, number.machine);
    }

    /// Pushes whether both of two `i64` have another sign than a third: the sum of two numbers did not fit
    /// if both have another sign than the result.
    void emitSignsDiffer(FunctionBuilder& code, Local first, Local second, Local third)
    {
        code.emit(LocalGet, first);
        code.emit(LocalGet, third);
        code.emit(I64Xor);
        code.emit(LocalGet, second);
        code.emit(LocalGet, third);
        code.emit(I64Xor);
        code.emit(I64And);
        code.constI64(0);
        code.emit(I64LtS);
    }

    /// `add`, `sub` and `mul` of integers of 64 bits, checked.
    void emitCheckedWide(Lowering& lowering, Expr const& expr, Number const& number, ArithOp op)
    {
        auto& code = lowering.code();
        auto const operands = Operands { code, wasm::I64 };
        auto const result = code.temporary(wasm::I64);
        operands.push(code);
        code.emit(number.info().arithmetic.at(std::to_underlying(op)).value());
        code.emit(LocalSet, result);
        lowering.failIf(expr, MarkKind::Overflow, [&] {
            if (op == ArithOp::Mul)
            {
                operands.push(code);
                lowering.call(
                    lowering.module().runtimeFunction(std::format("mul_overflows_{}", number.name)));
            }
            else if (!number.isSigned())
            {
                // A sum that wrapped around is below both operands; a difference wraps if left is below
                // right.
                code.emit(LocalGet, op == ArithOp::Add ? result.local() : operands.left.local());
                code.emit(LocalGet, op == ArithOp::Add ? operands.left.local() : operands.right.local());
                code.emit(I64LtU);
            }
            else if (op == ArithOp::Add)
            {
                emitSignsDiffer(code, operands.left, operands.right, result);
            }
            else
            {
                // left = result + right
                emitSignsDiffer(code, result, operands.right, operands.left);
            }
        });
        code.emit(LocalGet, result);
    }

    /// `add`, `sub` and `mul` of integers.
    void emitSum(Lowering& lowering, Expr const& expr, Number const& number, ArithOp op)
    {
        if (!lowering.openMark(expr, MarkKind::Overflow))
            lowering.code().emit(number.info().arithmetic.at(std::to_underlying(op)).value());
        else if (number.isSmall())
            emitCheckedSmall(lowering, expr, number, op);
        else
            emitCheckedWide(lowering, expr, number, op);
    }

    /// `div` and `mod` of integers.
    void emitDivision(Lowering& lowering, Expr const& expr, Number const& number, ArithOp op)
    {
        auto& code = lowering.code();
        auto const operands = Operands { code, number.info().value };
        lowering.failIf(expr, MarkKind::DivisionByZero, [&] {
            code.emit(LocalGet, operands.right);
            pushInteger(code, number, 0);
            emitComparison(code, number, CompareOp::Eq);
        });
        // Only the smallest number divided by -1 does not fit. Its remainder is 0, in WebAssembly too.
        if (op == ArithOp::Div && number.isSigned())
            lowering.failIf(expr, MarkKind::Overflow, [&] {
                code.emit(LocalGet, operands.left);
                pushInteger(code, number, number.least);
                emitComparison(code, number, CompareOp::Eq);
                code.emit(LocalGet, operands.right);
                pushInteger(code, number, -1);
                emitComparison(code, number, CompareOp::Eq);
                code.emit(I32And);
            });
        operands.push(code);
        code.emit(number.info().arithmetic.at(std::to_underlying(op)).value());
    }

    Lowered lowerArith(Lowering& lowering, Expr const& expr, ArithExpr const& arith)
    {
        if (isBigint(lowering, expr.type))
            return lowering.lowerAll(expr.children).transform([&] {
                emitBigintArithmetic(lowering, expr, arith.op);
            });
        return requireNumber(lowering, expr.type).and_then([&](Number const& number) {
            return lowering.lowerAll(expr.children).transform([&] {
                emitArithmetic(lowering, expr, number, arith.op);
            });
        });
    }

    Lowered lowerNegate(Lowering& lowering, Expr const& expr, NegateExpr const& /*kind*/)
    {
        if (isBigint(lowering, expr.type))
            return lowering.lowerAll(expr.children).transform([&] { emitBigintNegation(lowering); });
        return requireNumber(lowering, expr.type).and_then([&](Number const& number) {
            // 0 - x, but for floats, where that would turn 0.0 into 0.0 and not -0.0.
            if (!number.isFloat())
                pushInteger(lowering.code(), number, 0);
            return lowering.lowerAll(expr.children).transform([&] {
                if (number.isFloat())
                    lowering.code().emit(number.machine == Machine::F32 ? F32Neg : F64Neg);
                else
                    emitSum(lowering, expr, number, ArithOp::Sub);
            });
        });
    }

    // ---- Comparison and logic

    /// The answers of `order_values` in runtime.wat for which each operator holds, by CompareOp;
    /// Eq and Ne do not use it.
    constexpr auto OrdersThatHold = std::array { 0b000, 0b000, 0b001, 0b011, 0b100, 0b110 };

    /// Compares two values of any type, which stand on the stack as GenericValue.
    void emitGenericComparison(Lowering& lowering, CompareOp op)
    {
        auto& code = lowering.code();
        if (op == CompareOp::Eq || op == CompareOp::Ne)
        {
            lowering.call(lowering.module().runtimeFunction("equal_values"));
            if (op == CompareOp::Ne)
                code.emit(I32Eqz);
            return;
        }
        lowering.call(lowering.module().runtimeFunction("order_values"));
        code.constI32(OrdersThatHold.at(std::to_underlying(op)));
        code.emit(I32And);
        code.constI32(0);
        code.emit(I32Ne);
    }

    Lowered lowerCompare(Lowering& lowering, Expr const& expr, CompareExpr const& compare)
    {
        auto const type = lowering.expr(expr.children.front()).type;
        return representationOf(lowering.module(), type)
            .and_then([&](Representation const& representation) -> Lowered {
                auto const number = numberOf(lowering, type);
                auto const isUnit = representation.layout == Layout::Nothing;
                auto const isString =
                    lowering.module().tree().types()[type] == Type { PrimitiveType { Primitive::Str } };
                // Objects and lists look the same in a generic position.
                return lowering.lowerAll(expr.children).transform([&] {
                    if (number)
                        emitComparison(lowering.code(), *number, compare.op);
                    else if (isString)
                        emitStringComparison(lowering, compare.op);
                    else if (isBigint(lowering, type))
                        emitBigintComparison(lowering, compare.op);
                    else if (isUnit)
                        // There is only one value.
                        lowering.code().constI32(compare.op == CompareOp::Eq ? 1 : 0);
                    else
                        emitGenericComparison(lowering, compare.op);
                });
            });
    }

    Lowered lowerAnd(Lowering& lowering, Expr const& expr, AndExpr const& /*kind*/)
    {
        return lowering.lower(expr.children[0]).and_then([&] {
            return lowering.code().ifElse(
                wasm::I32,
                [&] { return lowering.lower(expr.children[1]); },
                [&] { lowering.code().constI32(0); });
        });
    }

    Lowered lowerOr(Lowering& lowering, Expr const& expr, OrExpr const& /*kind*/)
    {
        return lowering.lower(expr.children[0]).and_then([&] {
            return lowering.code().ifElse(
                wasm::I32,
                [&] { lowering.code().constI32(1); },
                [&] { return lowering.lower(expr.children[1]); });
        });
    }

    Lowered lowerNot(Lowering& lowering, Expr const& expr, NotExpr const& /*kind*/)
    {
        return lowering.lowerAll(expr.children).transform([&] { lowering.code().emit(I32Eqz); });
    }

    // ---- Conversion

    /// Pushes whether the float in @p value, without its fraction, does not fit into the integer type @p to.
    void emitFloatDoesNotFit(FunctionBuilder& code, Number const& from, Local value, Number const& to)
    {
        auto const whole = code.temporary(from.info().value);
        code.emit(LocalGet, value);
        code.emit(from.machine == Machine::F32 ? F32Trunc : F64Trunc);
        code.emit(LocalTee, whole);
        // Both ends are powers of two or 0, so either float type holds them. nan is in no range.
        pushFloat(code, from, static_cast<double>(to.least));
        emitComparison(code, from, CompareOp::Ge);
        code.emit(LocalGet, whole);
        pushFloat(code, from, std::ldexp(1.0, to.isSigned() ? to.bits - 1 : to.bits));
        emitComparison(code, from, CompareOp::Lt);
        code.emit(I32And);
        code.emit(I32Eqz);
    }

    /// Pushes whether the integer in @p value does not fit into the integer type @p to.
    void emitIntegerDoesNotFit(FunctionBuilder& code, Number const& from, Local value, Number const& to)
    {
        code.emit(LocalGet, value);
        emitConversion(code, from.machine, Machine::I64);
        if (from.machine == Machine::U64)
        {
            code.constI64(static_cast<int64_t>(to.most));
            code.emit(I64GtU);
        }
        else if (to.machine == Machine::U64)
        {
            code.constI64(0);
            code.emit(I64LtS);
        }
        else
        {
            emitIsOutside(code, to);
        }
    }

    Lowered lowerConvert(Lowering& lowering, Expr const& expr, ConvertExpr const& /*kind*/)
    {
        auto const source = lowering.expr(expr.children.front()).type;
        if (isBigint(lowering, source) || isBigint(lowering, expr.type))
            return lowering.lowerAll(expr.children).and_then([&] {
                return emitBigintConversion(lowering, expr, source, expr.type);
            });
        return requireNumber(lowering, source).and_then([&](Number const& from) {
            return requireNumber(lowering, expr.type).and_then([&](Number const& to) {
                return lowering.lowerAll(expr.children).transform([&] {
                    emitConvert(lowering, expr, from, to);
                });
            });
        });
    }

    // ---- Built-ins

    /// Lowers a shift. Children: the integer, and the amount, an `i64`.
    template <std::optional<Opcode> MachineInfo::* Shift>
    Lowered lowerShift(Lowering& lowering, Expr const& expr)
    {
        return requireInteger(lowering, expr.type).and_then([&](Number const& number) {
            return lowering.lowerAll(expr.children).transform([&] {
                auto& code = lowering.code();
                auto const amount = code.temporary(wasm::I64);
                code.emit(LocalSet, amount);
                lowering.failIf(expr, MarkKind::ShiftAmount, [&] {
                    // As an unsigned number, a negative amount is too large as well.
                    code.emit(LocalGet, amount);
                    code.constI64(number.bits);
                    code.emit(I64GeU);
                });
                code.emit(LocalGet, amount);
                emitConversion(code, Machine::I64, number.machine);
                code.emit((number.info().*Shift).value());
                emitTruncation(code, number);
            });
        });
    }

    constexpr auto BuiltinRules = std::to_array<BuiltinRule>({
        { .name = "shiftLeft", .lower = lowerShift<&MachineInfo::shiftLeft> },
        { .name = "shiftRight", .lower = lowerShift<&MachineInfo::shiftRight> },
    });

    constexpr auto Rules = std::array {
        rule<IntExpr, lowerInt>(),         rule<FloatExpr, lowerFloat>(),     rule<BoolExpr, lowerBool>(),
        rule<UnitExpr, lowerUnit>(),       rule<ArithExpr, lowerArith>(),     rule<NegateExpr, lowerNegate>(),
        rule<CompareExpr, lowerCompare>(), rule<AndExpr, lowerAnd>(),         rule<OrExpr, lowerOr>(),
        rule<NotExpr, lowerNot>(),         rule<ConvertExpr, lowerConvert>(),
    };
} // namespace

Machine emitWidePower(Lowering& lowering, Expr const& expr, Number const& number)
{
    auto& code = lowering.code();
    auto const operands = Operands { code, number.info().value };
    // An unsigned exponent has the mark too, but cannot fail.
    if (number.isSigned())
        lowering.failIf(expr, MarkKind::NegativeExponent, [&] {
            code.emit(LocalGet, operands.right);
            pushInteger(code, number, 0);
            emitComparison(code, number, CompareOp::Lt);
        });
    auto const wide = number.machine == Machine::U64 ? Machine::U64 : Machine::I64;
    code.emit(LocalGet, operands.left);
    emitConversion(code, number.machine, wide);
    code.emit(LocalGet, operands.right);
    emitConversion(code, number.machine, wide);
    lowering.call(lowering.module().runtimeFunction(wide == Machine::U64 ? "pow_u64" : "pow_i64"));
    return wide;
}

void emitNumberCheck(Lowering& lowering, Expr const& expr, Number const& number)
{
    if (!lowering.openMark(expr, MarkKind::NotANumber))
        return;
    auto& code = lowering.code();
    auto const result = code.temporary(number.info().value);
    code.emit(LocalTee, result);
    lowering.failIf(expr, MarkKind::NotANumber, [&] {
        // Only not-a-number differs from itself.
        code.emit(LocalGet, result);
        code.emit(LocalGet, result);
        emitComparison(code, number, CompareOp::Ne);
    });
}

void emitArithmetic(Lowering& lowering, Expr const& expr, Number const& number, ArithOp op)
{
    if (number.isFloat())
        emitFloatArithmetic(lowering, expr, number, op);
    else if (op == ArithOp::Pow)
        emitWideResult(lowering, expr, MarkKind::Overflow, emitWidePower(lowering, expr, number), number);
    else if (op == ArithOp::Div || op == ArithOp::Mod)
        emitDivision(lowering, expr, number, op);
    else
        emitSum(lowering, expr, number, op);
}

void emitConvert(Lowering& lowering, Expr const& expr, Number const& from, Number const& to)
{
    auto& code = lowering.code();
    // Only a conversion that can fail has a mark.
    if ((lowering.isRedirected(MarkKind::Narrowing) || !expr.marks.empty())
        && lowering.openMark(expr, MarkKind::Narrowing))
    {
        auto const value = code.temporary(from.info().value);
        code.emit(LocalSet, value);
        lowering.failIf(expr, MarkKind::Narrowing, [&] {
            if (from.isFloat())
                emitFloatDoesNotFit(code, from, value, to);
            else
                emitIntegerDoesNotFit(code, from, value, to);
        });
        code.emit(LocalGet, value);
    }
    emitConversion(code, from.machine, to.machine);
}

void emitTruncation(FunctionBuilder& code, Number const& number)
{
    if (number.bits >= 32)
        return;
    if (number.isSigned())
    {
        code.emit(number.bits == 8 ? I32Extend8S : I32Extend16S);
        return;
    }
    pushInteger(code, number, static_cast<int64_t>(number.most));
    code.emit(I32And);
}

void emitConversion(FunctionBuilder& code, Machine from, Machine to)
{
    if (auto const opcode = Conversions.at(std::to_underlying(from)).at(std::to_underlying(to)))
        code.emit(*opcode);
}

void emitWideResult(Lowering& lowering, Expr const& expr, MarkKind kind, Machine wide, Number const& number)
{
    auto& code = lowering.code();
    auto const isTooWide = code.temporary(wasm::I32);
    auto const result = code.temporary(wasm::I64);
    code.emit(LocalSet, isTooWide);
    code.emit(LocalSet, result);
    lowering.failIf(expr, kind, [&] {
        code.emit(LocalGet, isTooWide);
        if (number.isSmall())
        {
            code.emit(LocalGet, result);
            emitIsOutside(code, number);
            code.emit(I32Or);
        }
    });
    code.emit(LocalGet, result);
    emitConversion(code, wide, number.machine);
}

std::optional<uint64_t> literalBits(Number const& number, ExprKind const& kind)
{
    if (auto const* const integer = std::get_if<IntExpr>(&kind))
        return static_cast<uint64_t>(number.isSigned() ? parsed<int64_t>(integer->value)
                                                       : parsed<uint64_t>(integer->value));
    if (auto const* const boolean = std::get_if<BoolExpr>(&kind))
        return boolean->value ? 1 : 0;
    if (auto const* const real = std::get_if<FloatExpr>(&kind))
        return number.machine == Machine::F32 ? std::bit_cast<uint32_t>(static_cast<float>(real->value))
                                              : std::bit_cast<uint64_t>(real->value);
    return std::nullopt;
}

std::span<LoweringRule const> numberRules() noexcept
{
    return Rules;
}

std::span<BuiltinRule const> numberBuiltins() noexcept
{
    return BuiltinRules;
}

} // namespace endo::codegen
