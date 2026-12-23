// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <format>
#include <limits>
#include <optional>
#include <utility>
#include <variant>

#include <codegen/Lowering.hpp>

namespace endo::codegen
{

using namespace typedtree;
using wasm::Opcode;

namespace
{
    // ---- How each number type is computed

    /// What generated code computes a number type with. Integers of at most 32 bits are kept as `i32`,
    /// extended by their sign or by zeros.
    enum class Machine : uint8_t
    {
        SmallSigned,
        SmallUnsigned,
        I64,
        U64,
        F32,
        F64,
    };
    constexpr auto MachineCount = std::size_t { std::to_underlying(Machine::F64) } + 1;

    /// The instructions of one Machine.
    struct MachineInfo
    {
        wasm::ValueType value {};            ///< The WebAssembly type.
        std::array<Opcode, 6> comparison {}; ///< By CompareOp.
        /// By ArithOp, as far as there is an instruction. Of integers it ignores that a result may not fit.
        std::array<std::optional<Opcode>, 6> arithmetic {};
        std::optional<Opcode> shiftLeft;  ///< Of integers; ignores that bits may leave the type.
        std::optional<Opcode> shiftRight; ///< Of integers; keeps the sign of a signed one.
    };

    static_assert(std::to_underlying(CompareOp::Ge) + 1 == 6 && std::to_underlying(ArithOp::Pow) + 1 == 6);

    using enum Opcode;

    /// Where a table has no instruction.
    constexpr auto None = std::optional<Opcode> {};

    /// By Machine.
    constexpr auto Machines = std::array<MachineInfo, MachineCount> { {
        { .value = wasm::I32,
          .comparison = { I32Eq, I32Ne, I32LtS, I32LeS, I32GtS, I32GeS },
          .arithmetic = { I32Add, I32Sub, I32Mul, I32DivS, I32RemS, None },
          .shiftLeft = I32Shl,
          .shiftRight = I32ShrS },
        { .value = wasm::I32,
          .comparison = { I32Eq, I32Ne, I32LtU, I32LeU, I32GtU, I32GeU },
          .arithmetic = { I32Add, I32Sub, I32Mul, I32DivU, I32RemU, None },
          .shiftLeft = I32Shl,
          .shiftRight = I32ShrU },
        { .value = wasm::I64,
          .comparison = { I64Eq, I64Ne, I64LtS, I64LeS, I64GtS, I64GeS },
          .arithmetic = { I64Add, I64Sub, I64Mul, I64DivS, I64RemS, None },
          .shiftLeft = I64Shl,
          .shiftRight = I64ShrS },
        { .value = wasm::I64,
          .comparison = { I64Eq, I64Ne, I64LtU, I64LeU, I64GtU, I64GeU },
          .arithmetic = { I64Add, I64Sub, I64Mul, I64DivU, I64RemU, None },
          .shiftLeft = I64Shl,
          .shiftRight = I64ShrU },
        { .value = wasm::F32,
          .comparison = { F32Eq, F32Ne, F32Lt, F32Le, F32Gt, F32Ge },
          .arithmetic = { F32Add, F32Sub, F32Mul, F32Div, None, None } },
        { .value = wasm::F64,
          .comparison = { F64Eq, F64Ne, F64Lt, F64Le, F64Gt, F64Ge },
          .arithmetic = { F64Add, F64Sub, F64Mul, F64Div, None, None } },
    } };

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

    /// A number type of a fixed size, or `bool`.
    struct Number
    {
        std::string_view name; ///< Its name.
        Machine machine;       ///< What computes it.
        uint8_t bits;          ///< How many bits it has.
        int64_t least;         ///< The smallest value of an integer type.
        uint64_t most;         ///< The largest value of an integer type.

        [[nodiscard]] MachineInfo const& info() const { return Machines.at(std::to_underlying(machine)); }

        [[nodiscard]] bool isFloat() const { return machine == Machine::F32 || machine == Machine::F64; }

        [[nodiscard]] bool isSmall() const
        {
            return machine == Machine::SmallSigned || machine == Machine::SmallUnsigned;
        }

        [[nodiscard]] bool isSigned() const
        {
            return machine == Machine::SmallSigned || machine == Machine::I64;
        }
    };

    /// The number that a type of the tree is.
    /// @return The number; or nothing if it is none of a fixed size.
    std::optional<Number> numberOf(Lowering& lowering, TypeId type)
    {
        auto const* const primitive = std::get_if<PrimitiveType>(&lowering.module().tree().types()[type]);
        if (primitive == nullptr)
            return std::nullopt;
        auto const& info = primitiveInfo(primitive->primitive);
        auto const isWide = info.bits == 64;
        auto const unusedBits = 64U - info.bits;
        auto number = Number { .name = info.name, .machine = {}, .bits = info.bits, .least = 0, .most = 0 };
        switch (info.numberClass)
        {
            case NumberClass::Signed:
                number.machine = isWide ? Machine::I64 : Machine::SmallSigned;
                number.most = std::numeric_limits<uint64_t>::max() >> (unusedBits + 1);
                number.least = -static_cast<int64_t>(number.most) - 1;
                return number;
            case NumberClass::Unsigned:
                number.machine = isWide ? Machine::U64 : Machine::SmallUnsigned;
                number.most = std::numeric_limits<uint64_t>::max() >> unusedBits;
                return number;
            case NumberClass::Float: number.machine = isWide ? Machine::F64 : Machine::F32; return number;
            case NumberClass::BigInt: return std::nullopt;
            case NumberClass::None: break;
        }
        if (primitive->primitive != Primitive::Bool)
            return std::nullopt;
        number.machine = Machine::SmallUnsigned;
        number.most = 1;
        return number;
    }

    /// The number type of an operation of the tree.
    /// @return The type; or the error that it is not supported yet.
    std::expected<Number, CompileError> requireNumber(Lowering& lowering, TypeId type)
    {
        // Gives the error for a type without a representation.
        return representationOf(lowering.module(), type).transform([&](Representation const&) {
            auto const number = numberOf(lowering, type);
            if (!number)
                throw BuilderMisuse { "an operation on numbers has another type" };
            return *number;
        });
    }

    // ---- Pieces of code

    /// Pushes an integer as a value of @p number.
    void pushInteger(FunctionBuilder& code, Number const& number, int64_t value)
    {
        if (number.isSmall())
            code.constI32(static_cast<int32_t>(value));
        else
            code.constI64(value);
    }

    /// Pushes a float as a value of @p number.
    void pushFloat(FunctionBuilder& code, Number const& number, double value)
    {
        if (number.machine == Machine::F32)
            code.constF32(static_cast<float>(value));
        else
            code.constF64(value);
    }

    /// Compares the two values of @p number on the stack.
    void emitComparison(FunctionBuilder& code, Number const& number, CompareOp op)
    {
        code.emit(number.info().comparison.at(std::to_underlying(op)));
    }

    /// Converts the value on the stack, which has to fit.
    void emitConversion(FunctionBuilder& code, Machine from, Machine to)
    {
        if (auto const opcode = Conversions.at(std::to_underlying(from)).at(std::to_underlying(to)))
            code.emit(*opcode);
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
    void emitFloatArithmetic(Lowering& lowering, Number const& number, ArithOp op)
    {
        if (auto const opcode = number.info().arithmetic.at(std::to_underlying(op)))
        {
            lowering.code().emit(*opcode);
            return;
        }
        auto const value = number.info().value;
        lowering.code().emit(Call,
                             lowering.module().hostFunction(
                                 std::format("{}_{}", op == ArithOp::Mod ? "mod" : "pow", number.name),
                                 { .params = { value, value }, .results = { value } }));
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
        code.emit(
            Machines.at(std::to_underlying(Machine::I64)).arithmetic.at(std::to_underlying(op)).value());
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
                code.emit(Call,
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

    /// `pow` of integers, computed in 64 bits by the runtime module.
    void emitPower(Lowering& lowering, Expr const& expr, Number const& number)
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
        code.emit(Call, lowering.module().runtimeFunction(wide == Machine::U64 ? "pow_u64" : "pow_i64"));
        auto const overflows = code.temporary(wasm::I32);
        auto const result = code.temporary(wasm::I64);
        code.emit(LocalSet, overflows);
        code.emit(LocalSet, result);
        lowering.failIf(expr, MarkKind::Overflow, [&] {
            code.emit(LocalGet, overflows);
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

    void emitArithmetic(Lowering& lowering, Expr const& expr, Number const& number, ArithOp op)
    {
        if (number.isFloat())
            emitFloatArithmetic(lowering, number, op);
        else if (op == ArithOp::Pow)
            emitPower(lowering, expr, number);
        else if (op == ArithOp::Div || op == ArithOp::Mod)
            emitDivision(lowering, expr, number, op);
        else
            emitSum(lowering, expr, number, op);
    }

    Lowered lowerArith(Lowering& lowering, Expr const& expr, ArithExpr const& arith)
    {
        return requireNumber(lowering, expr.type).and_then([&](Number const& number) {
            return lowering.lowerAll(expr.children).transform([&] {
                emitArithmetic(lowering, expr, number, arith.op);
            });
        });
    }

    Lowered lowerNegate(Lowering& lowering, Expr const& expr, NegateExpr const& /*kind*/)
    {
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

    Lowered lowerCompare(Lowering& lowering, Expr const& expr, CompareExpr const& compare)
    {
        auto const type = lowering.expr(expr.children.front()).type;
        return representationOf(lowering.module(), type)
            .and_then([&](Representation const& representation) -> Lowered {
                auto const number = numberOf(lowering, type);
                auto const isUnit = representation.layout == Layout::Nothing;
                if (!number && !isUnit)
                {
                    auto const* const primitive =
                        std::get_if<PrimitiveType>(&lowering.module().tree().types()[type]);
                    return notSupported(
                        std::format("comparing values of type {}",
                                    primitive != nullptr ? primitiveInfo(primitive->primitive).name : "var"));
                }
                return lowering.lowerAll(expr.children).transform([&] {
                    if (number)
                        emitComparison(lowering.code(), *number, compare.op);
                    else
                        // There is only one value.
                        lowering.code().constI32(compare.op == CompareOp::Eq ? 1 : 0);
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

    void emitConvert(Lowering& lowering, Expr const& expr, Number const& from, Number const& to)
    {
        auto& code = lowering.code();
        // Only a conversion that can fail has a mark.
        if (!expr.marks.empty() && lowering.openMark(expr, MarkKind::Narrowing))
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

    Lowered lowerConvert(Lowering& lowering, Expr const& expr, ConvertExpr const& /*kind*/)
    {
        return requireNumber(lowering, lowering.expr(expr.children.front()).type)
            .and_then([&](Number const& from) {
                return requireNumber(lowering, expr.type).and_then([&](Number const& to) {
                    return lowering.lowerAll(expr.children).transform([&] {
                        emitConvert(lowering, expr, from, to);
                    });
                });
            });
    }

    // ---- Built-ins

    /// Drops the bits of the `i32` or `i64` on the stack that the integer type @p number does not have.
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

    /// Lowers a shift. Children: the integer, and the amount, an `i64`.
    template <std::optional<Opcode> MachineInfo::* Shift>
    Lowered lowerShift(Lowering& lowering, Expr const& expr)
    {
        return requireNumber(lowering, expr.type).and_then([&](Number const& number) {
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

std::span<LoweringRule const> numberRules() noexcept
{
    return Rules;
}

std::span<BuiltinRule const> numberBuiltins() noexcept
{
    return BuiltinRules;
}

} // namespace endo::codegen
