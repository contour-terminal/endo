// SPDX-License-Identifier: Apache-2.0
#include <array>
#include <functional>
#include <span>
#include <string_view>
#include <variant>

#include <codegen/Bigints.hpp>
#include <codegen/Lowering.hpp>
#include <codegen/Numbers.hpp>

/// Built-ins whose code depends on the number type they are called with.

namespace endo::codegen
{

using namespace typedtree;
using enum wasm::Opcode;

namespace
{
    /// The checks that built-ins do something else for than to end the program.
    constexpr auto OverflowOnly = std::array { MarkKind::Overflow };
    constexpr auto AllOfArithmetic =
        std::array { MarkKind::Overflow, MarkKind::DivisionByZero, MarkKind::NegativeExponent };
    constexpr auto NarrowingOnly = std::array { MarkKind::Narrowing };

    // ---- Results that may be missing

    /// Writes a call that returns an option.
    /// @param lowering The function under construction.
    /// @param expr The call.
    /// @param kinds The checks for which the result is `None` if they fail.
    /// @param pushValue Gets the type of the content and pushes it, with these checks.
    Lowered lowerOption(Lowering& lowering,
                        Expr const& expr,
                        std::span<MarkKind const> kinds,
                        std::function<Lowered(TypeId)> const& pushValue)
    {
        auto& module = lowering.module();
        auto& code = lowering.code();
        auto const content = std::get<OptionType>(module.tree().types()[expr.type]).value;
        auto const forms = formsOf(module, expr.type);
        auto const& some = forms[0];
        auto const descriptor = module.objects().descriptor(some);
        auto const none = module.objects().constant(forms[1]);
        if (!descriptor || !none)
            return std::unexpected { descriptor ? none.error() : descriptor.error() };
        return representationOf(module, content).and_then([&](Representation const& representation) {
            return code.block(refTo(module.runtimeType("object")), [&](Label done) {
                return code
                    .block({},
                           [&](Label isMissing) {
                               return lowering
                                   .redirectChecks(
                                       kinds,
                                       [&code, isMissing] { code.branch(isMissing); },
                                       [&] { return pushValue(content); })
                                   .transform([&] {
                                       changeRepresentation(
                                           module, code, representation, GenericRepresentation);
                                       auto const value = code.temporary(GenericValue);
                                       code.emit(LocalSet, value);
                                       code.emit(GlobalGet, *descriptor);
                                       code.emit(LocalGet, value);
                                       code.emit(StructNew, some.layout.type);
                                       code.branch(done);
                                   });
                           })
                    .transform([&] { code.emit(GlobalGet, *none); });
            });
        });
    }

    /// Writes a call of a function with one argument that returns an option.
    /// @param emitValue Gets the type of the content, and replaces the argument on the stack by it.
    Lowered lowerOptionOfArgument(Lowering& lowering,
                                  Expr const& expr,
                                  std::span<MarkKind const> kinds,
                                  std::function<Lowered(TypeId)> const& emitValue)
    {
        auto const child = expr.children.front();
        return representationOf(lowering.module(), lowering.expr(child).type)
            .and_then([&](Representation const& representation) {
                return lowering.lower(child).and_then([&] {
                    // The code of the option is in a block, which cannot reach what is on the stack.
                    auto& code = lowering.code();
                    auto const argument = code.temporary(representation.value);
                    code.emit(LocalSet, argument);
                    return lowerOption(lowering, expr, kinds, [&](TypeId content) {
                        code.emit(LocalGet, argument);
                        return emitValue(content);
                    });
                });
            });
    }

    /// Lowers `tryI8` and the others: the number without its fraction, if it fits.
    Lowered lowerTry(Lowering& lowering, Expr const& expr)
    {
        auto const from = lowering.expr(expr.children.front()).type;
        return lowerOptionOfArgument(lowering, expr, NarrowingOnly, [&](TypeId to) {
            if (isBigint(lowering, from) || isBigint(lowering, to))
                return emitBigintConversion(lowering, expr, from, to);
            return requireNumber(lowering, from).and_then([&](Number const& source) {
                return requireInteger(lowering, to).transform([&](Number const& target) {
                    emitConvert(lowering, expr, source, target);
                });
            });
        });
    }

    // ---- Sums

    /// Replaces the list on the stack by the sum of its elements, which have the type @p type.
    Lowered emitSumOfList(Lowering& lowering, Expr const& expr, TypeId type)
    {
        auto& module = lowering.module();
        if (isBigint(lowering, type))
        {
            lowering.call(module.runtimeFunction("sum_bigint"));
            return {};
        }
        return requireNumber(lowering, type).transform([&](Number const& number) {
            if (number.isFloat())
            {
                lowering.call(module.runtimeFunction(number.machine == Machine::F32 ? "sum_f32" : "sum_f64"));
                emitNumberCheck(lowering, expr, number);
                return;
            }
            lowering.code().constI32(number.isSigned() ? 1 : 0);
            lowering.call(module.runtimeFunction("sum_integers"));
            auto const wide = number.machine == Machine::U64 ? Machine::U64 : Machine::I64;
            emitWideResult(lowering, expr, MarkKind::Overflow, wide, number);
        });
    }

    Lowered lowerSum(Lowering& lowering, Expr const& expr)
    {
        return lowering.lowerAll(expr.children).and_then([&] {
            return emitSumOfList(lowering, expr, expr.type);
        });
    }

    Lowered lowerCheckedSum(Lowering& lowering, Expr const& expr)
    {
        return lowerOptionOfArgument(
            lowering, expr, OverflowOnly, [&](TypeId type) { return emitSumOfList(lowering, expr, type); });
    }

    // ---- The number without its sign

    Lowered lowerAbs(Lowering& lowering, Expr const& expr)
    {
        if (isBigint(lowering, expr.type))
            return lowering.lowerAll(expr.children).transform([&] { emitBigintMagnitude(lowering); });
        return requireNumber(lowering, expr.type).and_then([&](Number const& number) {
            return lowering.lowerAll(expr.children).transform([&] {
                auto& code = lowering.code();
                if (number.isFloat())
                    code.emit(number.machine == Machine::F32 ? F32Abs : F64Abs);
                if (!number.isSigned())
                    return;
                auto const value = code.temporary(number.info().value);
                code.emit(LocalSet, value);
                lowering.failIf(expr, MarkKind::Overflow, [&] {
                    code.emit(LocalGet, value);
                    pushInteger(code, number, number.least);
                    emitComparison(code, number, CompareOp::Eq);
                });
                pushInteger(code, number, 0);
                code.emit(LocalGet, value);
                code.emit(number.info().arithmetic.at(std::to_underlying(ArithOp::Sub)).value());
                code.emit(LocalGet, value);
                code.emit(LocalGet, value);
                pushInteger(code, number, 0);
                emitComparison(code, number, CompareOp::Lt);
                code.emit(Select);
            });
        });
    }

    // ---- Arithmetic whose result may not fit

    /// What to do with an operation.
    struct Operation
    {
        ArithOp op {};           ///< Which it is.
        bool isNegation = false; ///< Whether it is `0 - x`, and only x is given.
    };

    /// The operands of an operation, which have been evaluated.
    struct Operands
    {
        Number number;
        Temporary left;
        Temporary right;

        void push(FunctionBuilder& code) const
        {
            code.emit(LocalGet, left);
            code.emit(LocalGet, right);
        }
    };

    /// Evaluates the children of @p expr and hands them on.
    Lowered withOperands(Lowering& lowering,
                         Expr const& expr,
                         Operation const& operation,
                         std::function<Lowered(Operands const&)> const& body)
    {
        return requireInteger(lowering, lowering.expr(expr.children.front()).type)
            .and_then([&](Number const& number) {
                auto& code = lowering.code();
                if (operation.isNegation)
                    pushInteger(code, number, 0);
                return lowering.lowerAll(expr.children).and_then([&] {
                    auto const type = number.info().value;
                    auto const operands = Operands { .number = number,
                                                     .left = code.temporary(type),
                                                     .right = code.temporary(type) };
                    code.emit(LocalSet, operands.right);
                    code.emit(LocalSet, operands.left);
                    return body(operands);
                });
            });
    }

    template <Operation Op>
    Lowered lowerChecked(Lowering& lowering, Expr const& expr)
    {
        return withOperands(lowering, expr, Op, [&](Operands const& operands) {
            return lowerOption(lowering, expr, AllOfArithmetic, [&](TypeId /*type*/) {
                operands.push(lowering.code());
                emitArithmetic(lowering, expr, operands.number, Op.op);
                return Lowered {};
            });
        });
    }

    /// Computes, and pushes something else if the result does not fit.
    Lowered emitOrElse(Lowering& lowering,
                       Expr const& expr,
                       Operands const& operands,
                       ArithOp op,
                       std::function<void()> const& pushOther)
    {
        auto& code = lowering.code();
        return code.block(BlockShape { operands.number.info().value }, [&](Label done) {
            return lowering.redirectChecks(
                OverflowOnly,
                [&code, &pushOther, done] {
                    pushOther();
                    code.branch(done);
                },
                [&] {
                    operands.push(code);
                    emitArithmetic(lowering, expr, operands.number, op);
                    return Lowered {};
                });
        });
    }

    template <Operation Op>
    Lowered lowerWrapping(Lowering& lowering, Expr const& expr)
    {
        return withOperands(lowering, expr, Op, [&](Operands const& operands) {
            auto& code = lowering.code();
            auto const& number = operands.number;
            // Only the smallest number divided by -1 does not fit, and its bits are those of the smallest
            // again.
            if (Op.op == ArithOp::Div)
                return emitOrElse(
                    lowering, expr, operands, Op.op, [&] { pushInteger(code, number, number.least); });
            operands.push(code);
            if (Op.op == ArithOp::Pow)
            {
                auto const wide = emitWidePower(lowering, expr, number);
                code.emit(Drop);
                emitConversion(code, wide, number.machine);
            }
            else
            {
                code.emit(number.info().arithmetic.at(std::to_underlying(Op.op)).value());
            }
            emitTruncation(code, number);
            return Lowered {};
        });
    }

    /// Pushes whether the exact result of an operation is below the smallest value of its type, if it is
    /// known to be outside of the type.
    void pushIsBelow(FunctionBuilder& code, Operands const& operands, ArithOp op)
    {
        auto const& number = operands.number;
        auto const pushIsNegative = [&](Local local) {
            code.emit(LocalGet, local);
            pushInteger(code, number, 0);
            emitComparison(code, number, CompareOp::Lt);
        };
        switch (op)
        {
            case ArithOp::Add: pushIsNegative(operands.right); break;
            case ArithOp::Sub:
                // left - right is below for a positive right, also of an unsigned type.
                pushIsNegative(operands.right);
                code.emit(I32Eqz);
                break;
            case ArithOp::Mul:
                pushIsNegative(operands.left);
                pushIsNegative(operands.right);
                code.emit(I32Ne);
                break;
            case ArithOp::Pow:
                // A negative number to an odd power.
                pushIsNegative(operands.left);
                code.emit(LocalGet, operands.right);
                emitConversion(code, number.machine, Machine::SmallUnsigned);
                code.constI32(1);
                code.emit(I32And);
                code.emit(I32And);
                break;
            case ArithOp::Div:
            case ArithOp::Mod: code.constI32(0); break;
        }
    }

    template <Operation Op>
    Lowered lowerSaturating(Lowering& lowering, Expr const& expr)
    {
        return withOperands(lowering, expr, Op, [&](Operands const& operands) {
            return emitOrElse(lowering, expr, operands, Op.op, [&] {
                auto& code = lowering.code();
                pushInteger(code, operands.number, operands.number.least);
                pushInteger(code, operands.number, static_cast<int64_t>(operands.number.most));
                pushIsBelow(code, operands, Op.op);
                code.emit(Select);
            });
        });
    }

    // ---- Lists

    /// Lowers a call of `rangeStep`: first number, distance, last number.
    Lowered lowerRangeStep(Lowering& lowering, Expr const& expr)
    {
        auto& module = lowering.module();
        auto const type = std::get<ListType>(module.tree().types()[expr.type]).element;
        return requireInteger(lowering, type).and_then([&](Number const& number) {
            auto& code = lowering.code();
            auto const wide = number.machine == Machine::U64 ? Machine::U64 : Machine::I64;
            auto numbers = std::array { code.temporary(wasm::I64),
                                        code.temporary(wasm::I64),
                                        code.temporary(wasm::I64) };
            for (auto const& [child, local]: std::views::zip(expr.children, numbers))
            {
                if (auto lowered = lowering.lower(child); !lowered)
                    return lowered;
                emitConversion(code, number.machine, wide);
                code.emit(LocalSet, local);
            }
            auto const& [first, distance, last] = numbers;
            for (auto const& local: numbers)
                code.emit(LocalGet, local);
            code.constI32(number.isSigned() ? 1 : 0);
            lowering.call(module.runtimeFunction("count_steps"));

            auto const isEmpty = code.temporary(wasm::I32);
            auto const steps = code.temporary(wasm::I64);
            auto const cell = module.runtimeType("cell");
            auto const list = code.temporary(refOrNullTo(cell));
            code.emit(LocalSet, isEmpty);
            code.emit(LocalSet, steps);
            code.emit(RefNull, refOrNullTo(cell));
            code.emit(LocalSet, list);
            code.emit(LocalGet, isEmpty);
            code.emit(I32Eqz);
            auto const representation = representationOf(module, type).value();
            // From the last number to the first, as a list grows at its front.
            return code
                .ifThen([&] {
                    return lowering.countdown().duringLoop([&] {
                        code.loop({}, [&](Label next) {
                            lowering.countdown().count();
                            code.emit(LocalGet, first);
                            code.emit(LocalGet, steps);
                            code.emit(LocalGet, distance);
                            code.emit(I64Mul);
                            code.emit(I64Add);
                            emitConversion(code, wide, number.machine);
                            changeRepresentation(module, code, representation, Element);
                            code.emit(LocalGet, list);
                            code.emit(StructNew, cell);
                            code.emit(LocalSet, list);
                            code.emit(LocalGet, steps);
                            code.emit(I64Eqz);
                            code.emit(I32Eqz);
                            code.ifThen([&] {
                                code.emit(LocalGet, steps);
                                code.constI64(1);
                                code.emit(I64Sub);
                                code.emit(LocalSet, steps);
                                code.branch(next);
                            });
                        });
                        return Lowered {};
                    });
                })
                .transform([&] { code.emit(LocalGet, list); });
        });
    }

    // ---- Records of one number

    /// Lowers `Size.fromKB` and the like: a record whose only field is the argument times @p Factor.
    template <int64_t Factor>
    Lowered lowerUnit(Lowering& lowering, Expr const& expr)
    {
        auto& module = lowering.module();
        auto const form = formsOf(module, expr.type).front();
        return module.objects().descriptor(form).and_then([&](GlobalRef descriptor) {
            return requireInteger(lowering, lowering.expr(expr.children.front()).type)
                .and_then([&](Number const& number) {
                    return lowering.lowerAll(expr.children).transform([&] {
                        auto& code = lowering.code();
                        if (Factor != 1)
                        {
                            pushInteger(code, number, Factor);
                            emitArithmetic(lowering, expr, number, ArithOp::Mul);
                        }
                        auto const value = code.temporary(wasm::I64);
                        code.emit(LocalSet, value);
                        code.emit(GlobalGet, descriptor);
                        code.emit(LocalGet, value);
                        code.emit(StructNew, form.layout.type);
                    });
                });
        });
    }

    constexpr auto KiB = int64_t { 1024 };
    constexpr auto Second = int64_t { 1000 };
    constexpr auto Minute = 60 * Second;
    constexpr auto Hour = 60 * Minute;
    constexpr auto Day = 24 * Hour;

    constexpr auto Add = Operation { .op = ArithOp::Add };
    constexpr auto Sub = Operation { .op = ArithOp::Sub };
    constexpr auto Mul = Operation { .op = ArithOp::Mul };
    constexpr auto Div = Operation { .op = ArithOp::Div };
    constexpr auto Mod = Operation { .op = ArithOp::Mod };
    constexpr auto Neg = Operation { .op = ArithOp::Sub, .isNegation = true };
    constexpr auto Pow = Operation { .op = ArithOp::Pow };

    constexpr auto BuiltinRules = std::to_array<BuiltinRule>({
        { .name = "abs", .lower = lowerAbs },
        { .name = "sum", .lower = lowerSum },
        { .name = "checkedSum", .lower = lowerCheckedSum },

        { .name = "checkedAdd", .lower = lowerChecked<Add> },
        { .name = "checkedSub", .lower = lowerChecked<Sub> },
        { .name = "checkedMul", .lower = lowerChecked<Mul> },
        { .name = "checkedDiv", .lower = lowerChecked<Div> },
        { .name = "checkedMod", .lower = lowerChecked<Mod> },
        { .name = "checkedNeg", .lower = lowerChecked<Neg> },
        { .name = "checkedPow", .lower = lowerChecked<Pow> },

        { .name = "wrappingAdd", .lower = lowerWrapping<Add> },
        { .name = "wrappingSub", .lower = lowerWrapping<Sub> },
        { .name = "wrappingMul", .lower = lowerWrapping<Mul> },
        { .name = "wrappingDiv", .lower = lowerWrapping<Div> },
        { .name = "wrappingNeg", .lower = lowerWrapping<Neg> },
        { .name = "wrappingPow", .lower = lowerWrapping<Pow> },

        { .name = "saturatingAdd", .lower = lowerSaturating<Add> },
        { .name = "saturatingSub", .lower = lowerSaturating<Sub> },
        { .name = "saturatingMul", .lower = lowerSaturating<Mul> },
        { .name = "saturatingDiv", .lower = lowerSaturating<Div> },
        { .name = "saturatingNeg", .lower = lowerSaturating<Neg> },
        { .name = "saturatingPow", .lower = lowerSaturating<Pow> },

        { .name = "tryI8", .lower = lowerTry },
        { .name = "tryI16", .lower = lowerTry },
        { .name = "tryI32", .lower = lowerTry },
        { .name = "tryI64", .lower = lowerTry },
        { .name = "tryU8", .lower = lowerTry },
        { .name = "tryU16", .lower = lowerTry },
        { .name = "tryU32", .lower = lowerTry },
        { .name = "tryU64", .lower = lowerTry },
        { .name = "tryBigint", .lower = lowerTry },

        { .name = "rangeStep", .lower = lowerRangeStep },

        { .name = "Size.fromBytes", .lower = lowerUnit<1> },
        { .name = "Size.fromKB", .lower = lowerUnit<KiB> },
        { .name = "Size.fromMB", .lower = lowerUnit<KiB * KiB> },
        { .name = "Size.fromGB", .lower = lowerUnit<KiB * KiB * KiB> },
        { .name = "Size.fromTB", .lower = lowerUnit<KiB * KiB * KiB * KiB> },
        { .name = "TimeSpan.fromMilliseconds", .lower = lowerUnit<1> },
        { .name = "TimeSpan.fromSeconds", .lower = lowerUnit<Second> },
        { .name = "TimeSpan.fromMinutes", .lower = lowerUnit<Minute> },
        { .name = "TimeSpan.fromHours", .lower = lowerUnit<Hour> },
        { .name = "TimeSpan.fromDays", .lower = lowerUnit<Day> },
        { .name = "FileMode.fromBits", .lower = lowerUnit<1> },
    });
} // namespace

std::span<BuiltinRule const> libraryBuiltins() noexcept
{
    return BuiltinRules;
}

} // namespace endo::codegen
