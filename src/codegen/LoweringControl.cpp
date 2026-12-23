// SPDX-License-Identifier: Apache-2.0
#include <core/Overloaded.hpp>

#include <array>
#include <span>
#include <variant>

#include <codegen/Lowering.hpp>
#include <codegen/Numbers.hpp>

namespace endo::codegen
{

using namespace typedtree;
using enum wasm::Opcode;

namespace
{
    // ---- Locals and top-level values

    Lowered lowerLocal(Lowering& lowering, Expr const& /*expr*/, LocalExpr const& local)
    {
        lowering.storageOf(local.local).read(lowering.code());
        return {};
    }

    Lowered lowerTopLevel(Lowering& lowering, Expr const& expr, TopLevelExpr const& topLevel)
    {
        auto& module = lowering.module();
        auto const id = topLevel.target.binding;
        if (std::holds_alternative<Function>(module.tree().binding(id).definition))
            return notSupported("functions as values");
        return representationOf(module, expr.type).transform([&](Representation const& wanted) {
            auto const& storage = module.value(id);
            storage.read(lowering.code());
            changeRepresentation(module, lowering.code(), storage.representation(), wanted);
        });
    }

    /// Sets @p storage to the value of the only child of @p expr.
    Lowered writeChild(Lowering& lowering, Expr const& expr, LocalStorage const& storage)
    {
        return storage.write(lowering.code(), [&] {
            return lowering.lowerAs(expr.children.front(), storage.representation());
        });
    }

    Lowered lowerLet(Lowering& lowering, Expr const& expr, LetExpr const& let)
    {
        auto const type = lowering.expr(expr.children.front()).type;
        return representationOf(lowering.module(), type).and_then([&](Representation const& representation) {
            return writeChild(lowering, expr, lowering.declareLocal(let.local, let.name, representation));
        });
    }

    Lowered lowerInitTopLevel(Lowering& lowering, Expr const& expr, InitTopLevelExpr const& init)
    {
        return writeChild(lowering, expr, lowering.module().value(init.binding));
    }

    Lowered lowerAssign(Lowering& lowering, Expr const& expr, AssignExpr const& assign)
    {
        auto const& storage = std::visit(
            core::Overloaded {
                [&](LocalRef const& target) -> auto const& { return lowering.storageOf(target.local); },
                [&](TopLevelRef const& target) -> auto const& {
                    return lowering.module().value(target.binding);
                },
            },
            assign.target);
        return writeChild(lowering, expr, storage);
    }

    // ---- Blocks and branches

    Lowered lowerBlock(Lowering& lowering, Expr const& expr, BlockExpr const& block)
    {
        if (!block.cleanup.empty())
            return notSupported("cleanup of a block");
        // All but the last are of type unit, which leaves nothing on the stack.
        return lowering.lowerAll(expr.children);
    }

    Lowered lowerIf(Lowering& lowering, Expr const& expr, IfExpr const& /*kind*/)
    {
        return representationOf(lowering.module(), expr.type).and_then([&](Representation const& result) {
            return lowering.lower(expr.children[0]).and_then([&] {
                return lowering.code().ifElse(
                    result.layout == Layout::Nothing ? BlockShape {} : BlockShape { result.value },
                    [&] { return lowering.lower(expr.children[1]); },
                    [&] { return lowering.lower(expr.children[2]); });
            });
        });
    }

    // ---- Loops

    Lowered lowerWhile(Lowering& lowering, Expr const& expr, WhileExpr const& /*kind*/)
    {
        auto& code = lowering.code();
        return lowering.countdown().duringLoop([&] {
            return code.block({}, [&](Label end) {
                return code.loop({}, [&](Label next) {
                    return lowering.lower(expr.children[0])
                        .and_then([&] {
                            code.emit(I32Eqz);
                            code.branchIf(end);
                            lowering.countdown().count();
                            return lowering.lowerLoopBody({ .end = end, .next = next }, expr.children[1]);
                        })
                        .transform([&] { code.branch(next); });
                });
            });
        });
    }

    /// The numbers of a `forRange` while it runs.
    struct RangeState
    {
        Temporary current; ///< The number of this iteration.
        Temporary step;    ///< What is added for the next one.
        Temporary last;    ///< The end of the range; it need not be reached.
        Temporary more;    ///< How many iterations follow this one, as an unsigned number.
    };

    /// Pushes how many steps fit between two numbers, as an unsigned number. Nothing here can overflow: the
    /// distance of two numbers of a type always fits into its unsigned counterpart.
    /// @param code The function under construction.
    /// @param number Their type.
    /// @param from The smaller one.
    /// @param to The larger one.
    /// @param pushStep Pushes the size of a step, which is not 0.
    void pushStepsBetween(
        FunctionBuilder& code, Number const& number, Local from, Local to, PlainBody auto const& pushStep)
    {
        code.emit(LocalGet, to);
        code.emit(LocalGet, from);
        code.emit(number.isSmall() ? I32Sub : I64Sub);
        pushStep();
        code.emit(number.isSmall() ? I32DivU : I64DivU);
    }

    /// Sets `more`, or goes to @p end if there is no iteration at all.
    void countIterations(FunctionBuilder& code, Number const& number, RangeState const& range, Label end)
    {
        auto const leaveIf = [&](Local left, CompareOp op, auto const& pushRight) {
            code.emit(LocalGet, left);
            pushRight();
            emitComparison(code, number, op);
            code.branchIf(end);
        };
        auto const pushZero = [&] {
            pushInteger(code, number, 0);
        };
        auto const pushLast = [&] {
            code.emit(LocalGet, range.last);
        };
        auto const countUp = [&] {
            leaveIf(range.current, CompareOp::Gt, pushLast);
            pushStepsBetween(
                code, number, range.current, range.last, [&] { code.emit(LocalGet, range.step); });
        };
        auto const countDown = [&] {
            leaveIf(range.current, CompareOp::Lt, pushLast);
            pushStepsBetween(code, number, range.last, range.current, [&] {
                // Right for the smallest number too, as it is read as an unsigned one.
                pushZero();
                code.emit(LocalGet, range.step);
                code.emit(number.isSmall() ? I32Sub : I64Sub);
            });
        };

        leaveIf(range.step, CompareOp::Eq, pushZero);
        if (number.isSigned())
        {
            code.emit(LocalGet, range.step);
            pushZero();
            emitComparison(code, number, CompareOp::Gt);
            code.ifElse(number.info().value, countUp, countDown);
        }
        else
        {
            countUp();
        }
        code.emit(LocalSet, range.more);
    }

    /// Goes to @p next with the next number, unless there is none.
    void startNextIteration(FunctionBuilder& code, Number const& number, RangeState const& range, Label next)
    {
        code.emit(LocalGet, range.more);
        code.emit(number.isSmall() ? I32Eqz : I64Eqz);
        code.emit(I32Eqz);
        code.ifThen([&] {
            code.emit(LocalGet, range.more);
            pushInteger(code, number, 1);
            code.emit(number.isSmall() ? I32Sub : I64Sub);
            code.emit(LocalSet, range.more);
            code.emit(LocalGet, range.current);
            code.emit(LocalGet, range.step);
            code.emit(number.isSmall() ? I32Add : I64Add);
            code.emit(LocalSet, range.current);
            code.branch(next);
        });
    }

    Lowered lowerForRange(Lowering& lowering, Expr const& expr, ForRangeExpr const& loop)
    {
        auto const type = lowering.expr(expr.children.front()).type;
        auto const number = requireNumber(lowering, type);
        auto const representation = representationOf(lowering.module(), type);
        if (!number)
            return std::unexpected { number.error() };
        auto& code = lowering.code();
        auto const& local = lowering.declareLocal(loop.local, loop.name, *representation);
        return lowering.lowerAll(std::span { expr.children }.first<3>()).and_then([&] {
            auto const value = number->info().value;
            auto const range = RangeState { .current = code.temporary(value),
                                            .step = code.temporary(value),
                                            .last = code.temporary(value),
                                            .more = code.temporary(value) };
            code.emit(LocalSet, range.last);
            code.emit(LocalSet, range.step);
            code.emit(LocalSet, range.current);
            return lowering.countdown().duringLoop([&] {
                return code.block({}, [&](Label end) {
                    countIterations(code, *number, range, end);
                    return code.loop({}, [&](Label start) {
                        lowering.countdown().count();
                        return local
                            .write(code,
                                   [&] {
                                       code.emit(LocalGet, range.current);
                                       return Lowered {};
                                   })
                            .and_then([&] {
                                return code.block({}, [&](Label next) {
                                    return lowering.lowerLoopBody({ .end = end, .next = next },
                                                                  expr.children[3]);
                                });
                            })
                            .transform([&] { startNextIteration(code, *number, range, start); });
                    });
                });
            });
        });
    }

    Lowered lowerBreak(Lowering& lowering, Expr const& /*expr*/, BreakExpr const& /*kind*/)
    {
        lowering.code().branch(lowering.innermostLoop().end);
        return {};
    }

    Lowered lowerContinue(Lowering& lowering, Expr const& /*expr*/, ContinueExpr const& /*kind*/)
    {
        lowering.code().branch(lowering.innermostLoop().next);
        return {};
    }

    Lowered lowerUnreachable(Lowering& lowering, Expr const& expr, UnreachableExpr const& /*kind*/)
    {
        // Both ends leave the code after it unreachable, which needs no value on the stack.
        if (auto const mark = lowering.openMark(expr, MarkKind::Unreachable))
            lowering.fail(*mark);
        else
            lowering.code().emit(Unreachable);
        return {};
    }

    constexpr auto Rules = std::array {
        rule<LocalExpr, lowerLocal>(),
        rule<TopLevelExpr, lowerTopLevel>(),
        rule<LetExpr, lowerLet>(),
        rule<InitTopLevelExpr, lowerInitTopLevel>(),
        rule<AssignExpr, lowerAssign>(),
        rule<BlockExpr, lowerBlock>(),
        rule<IfExpr, lowerIf>(),
        rule<WhileExpr, lowerWhile>(),
        rule<ForRangeExpr, lowerForRange>(),
        rule<BreakExpr, lowerBreak>(),
        rule<ContinueExpr, lowerContinue>(),
        rule<UnreachableExpr, lowerUnreachable>(),
    };
} // namespace

std::span<LoweringRule const> controlRules() noexcept
{
    return Rules;
}

} // namespace endo::codegen
