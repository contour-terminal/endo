// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstddef>
#include <expected>
#include <ranges>
#include <span>
#include <string_view>
#include <variant>
#include <vector>

#include <codegen/Loops.hpp>
#include <codegen/Lowering.hpp>
#include <codegen/Numbers.hpp>
#include <codegen/Objects.hpp>
#include <codegen/Sequences.hpp>

namespace endo::codegen
{

using namespace typedtree;
using enum wasm::Opcode;

namespace
{
    using State = std::expected<std::vector<Representation>, CompileError>;

    /// Sets @p storage to what @p push pushes, which cannot fail.
    void set(FunctionBuilder& code, LocalStorage const& storage, PlainBody auto const& push)
    {
        auto const written = storage.write(code, [&] {
            push();
            return Lowered {};
        });
        if (!written)
            throw BuilderMisuse { "writing a value failed that cannot fail" };
    }

    /// Binds the local of a loop to the element that @p push pushes in generic form.
    Lowered bindElement(
        LoopParts const& loop, LocalId local, std::string_view name, TypeId type, PlainBody auto const& push)
    {
        auto const& [lowering, expr, state] = loop;
        return representationOf(lowering.module(), type).transform([&](Representation const& representation) {
            set(lowering.code(), lowering.declareLocal(local, name, representation), [&] {
                push();
                changeRepresentation(
                    lowering.module(), lowering.code(), GenericRepresentation, representation);
            });
        });
    }

    // ---- While

    State whileState(Lowering& /*lowering*/, Expr const& /*expr*/)
    {
        return {};
    }

    Lowered enterWhile(LoopParts const& loop, Label end)
    {
        return loop.lowering.lower(loop.expr.children[0]).transform([&] {
            loop.lowering.code().emit(I32Eqz);
            loop.lowering.code().branchIf(end);
            loop.lowering.countdown().count();
        });
    }

    // ---- Numbers

    /// The numbers of a `forRange` while it runs.
    struct RangeState
    {
        LocalStorage const& current; ///< The number of this iteration.
        LocalStorage const& step;    ///< What is added for the next one.
        LocalStorage const& last;    ///< The end of the range; it need not be reached.
        LocalStorage const& more;    ///< How many iterations follow this one, as an unsigned number.
    };

    RangeState rangeOf(LoopParts const& loop)
    {
        return {
            .current = loop.state[0], .step = loop.state[1], .last = loop.state[2], .more = loop.state[3]
        };
    }

    /// The type of the numbers, which rangeState() has checked.
    Number numberIn(LoopParts const& loop)
    {
        return numberOf(loop.lowering, loop.lowering.expr(loop.expr.children.front()).type).value();
    }

    State rangeState(Lowering& lowering, Expr const& expr)
    {
        auto const type = lowering.expr(expr.children.front()).type;
        return requireNumber(lowering, type)
            .and_then([&](Number const&) { return representationOf(lowering.module(), type); })
            .transform([](Representation const& number) { return std::vector(4, number); });
    }

    Lowered evaluateRange(LoopParts const& loop)
    {
        auto const range = rangeOf(loop);
        auto const parts = std::array { &range.current, &range.step, &range.last };
        for (auto const& [child, part]: std::views::zip(loop.expr.children, parts))
            if (auto written = part->write(loop.lowering.code(), [&] { return loop.lowering.lower(child); });
                !written)
                return written;
        return {};
    }

    /// Pushes how many steps fit between two numbers, as an unsigned number. Nothing here can overflow: the
    /// distance of two numbers of a type always fits into its unsigned counterpart.
    /// @param code The function under construction.
    /// @param number Their type.
    /// @param from The smaller one.
    /// @param to The larger one.
    /// @param pushStep Pushes the size of a step, which is not 0.
    void pushStepsBetween(FunctionBuilder& code,
                          Number const& number,
                          LocalStorage const& from,
                          LocalStorage const& to,
                          PlainBody auto const& pushStep)
    {
        to.read(code);
        from.read(code);
        code.emit(number.isSmall() ? I32Sub : I64Sub);
        pushStep();
        code.emit(number.isSmall() ? I32DivU : I64DivU);
    }

    /// Sets `more`, or goes to @p end if there is no iteration at all.
    void countIterations(LoopParts const& loop, Label end)
    {
        auto& code = loop.lowering.code();
        auto const number = numberIn(loop);
        auto const range = rangeOf(loop);
        auto const leaveIf = [&](LocalStorage const& left, CompareOp op, auto const& pushRight) {
            left.read(code);
            pushRight();
            emitComparison(code, number, op);
            code.branchIf(end);
        };
        auto const pushZero = [&] {
            pushInteger(code, number, 0);
        };
        auto const pushLast = [&] {
            range.last.read(code);
        };
        auto const countUp = [&] {
            leaveIf(range.current, CompareOp::Gt, pushLast);
            pushStepsBetween(code, number, range.current, range.last, [&] { range.step.read(code); });
        };
        auto const countDown = [&] {
            leaveIf(range.current, CompareOp::Lt, pushLast);
            pushStepsBetween(code, number, range.last, range.current, [&] {
                // Right for the smallest number too, as it is read as an unsigned one.
                pushZero();
                range.step.read(code);
                code.emit(number.isSmall() ? I32Sub : I64Sub);
            });
        };

        leaveIf(range.step, CompareOp::Eq, pushZero);
        set(code, range.more, [&] {
            if (!number.isSigned())
            {
                countUp();
                return;
            }
            range.step.read(code);
            pushZero();
            emitComparison(code, number, CompareOp::Gt);
            code.ifElse(number.info().value, countUp, countDown);
        });
    }

    Lowered enterRange(LoopParts const& loop, Label /*end*/)
    {
        auto& code = loop.lowering.code();
        auto const& current = loop.state.front();
        auto const& kind = std::get<ForRangeExpr>(loop.expr.kind);
        loop.lowering.countdown().count();
        set(code, loop.lowering.declareLocal(kind.local, kind.name, current.representation()), [&] {
            current.read(code);
        });
        return {};
    }

    /// Goes to @p start with the next number, unless there is none.
    void advanceRange(LoopParts const& loop, Label start)
    {
        auto& code = loop.lowering.code();
        auto const number = numberIn(loop);
        auto const range = rangeOf(loop);
        range.more.read(code);
        code.emit(number.isSmall() ? I32Eqz : I64Eqz);
        code.emit(I32Eqz);
        code.ifThen([&] {
            set(code, range.more, [&] {
                range.more.read(code);
                pushInteger(code, number, 1);
                code.emit(number.isSmall() ? I32Sub : I64Sub);
            });
            set(code, range.current, [&] {
                range.current.read(code);
                range.step.read(code);
                code.emit(number.isSmall() ? I32Add : I64Add);
            });
            code.branch(start);
        });
    }

    // ---- Lists

    State listState(Lowering& lowering, Expr const& expr)
    {
        // The cells still to come.
        return representationOf(lowering.module(), lowering.expr(expr.children[0]).type)
            .transform([](Representation const& list) { return std::vector { list }; });
    }

    Lowered evaluateList(LoopParts const& loop)
    {
        return loop.state[0].write(loop.lowering.code(),
                                   [&] { return loop.lowering.lower(loop.expr.children[0]); });
    }

    Lowered enterList(LoopParts const& loop, Label end)
    {
        auto const& [lowering, expr, state] = loop;
        auto& module = lowering.module();
        auto& code = lowering.code();
        auto const& rest = state[0];
        auto const& kind = std::get<ForListExpr>(expr.kind);
        rest.read(code);
        code.emit(RefIsNull);
        code.branchIf(end);
        lowering.countdown().count();
        auto const list = lowering.expr(expr.children[0]).type;
        auto const element = std::get<ListType>(module.tree().types()[list]).element;
        return bindElement(loop,
                           kind.local,
                           kind.name,
                           element,
                           [&] {
                               rest.read(code);
                               readCell(module, code, CellField::Head);
                           })
            .transform([&] {
                // Before the body, so that the loop does not keep what it is done with.
                set(code, rest, [&] {
                    rest.read(code);
                    readCell(module, code, CellField::Tail);
                });
            });
    }

    // ---- Sequences

    State sequenceState(Lowering& lowering, Expr const& /*expr*/)
    {
        return std::vector { frameRepresentation(lowering.module()) };
    }

    Lowered evaluateSequence(LoopParts const& loop)
    {
        return loop.state[0].write(loop.lowering.code(), [&] {
            return loop.lowering.lower(loop.expr.children[0]).transform([&] {
                startTraversal(loop.lowering);
            });
        });
    }

    Lowered enterSequence(LoopParts const& loop, Label end)
    {
        auto const& [lowering, expr, state] = loop;
        auto& code = lowering.code();
        auto const& frame = state[0];
        auto const& kind = std::get<ForSeqExpr>(expr.kind);
        advanceTraversal(lowering, frame);
        frame.read(code);
        code.emit(RefIsNull);
        code.branchIf(end);
        lowering.countdown().count();
        auto const sequence = lowering.expr(expr.children[0]).type;
        auto const element = std::get<SeqType>(lowering.module().tree().types()[sequence]).element;
        return bindElement(loop, kind.local, kind.name, element, [&] { pushElement(lowering, frame); });
    }

    // ---- All loops

    constexpr auto LoopRules = std::to_array<LoopRule>({
        { .kind = KindPosition<WhileExpr>,
          .state = whileState,
          .evaluate = nullptr,
          .begin = nullptr,
          .enter = enterWhile,
          .advance = nullptr },
        { .kind = KindPosition<ForRangeExpr>,
          .state = rangeState,
          .evaluate = evaluateRange,
          .begin = countIterations,
          .enter = enterRange,
          .advance = advanceRange },
        { .kind = KindPosition<ForListExpr>,
          .state = listState,
          .evaluate = evaluateList,
          .begin = nullptr,
          .enter = enterList,
          .advance = nullptr },
        { .kind = KindPosition<ForSeqExpr>,
          .state = sequenceState,
          .evaluate = evaluateSequence,
          .begin = nullptr,
          .enter = enterSequence,
          .advance = nullptr },
    });

    /// Writes a loop as one of WebAssembly, with its state in locals.
    Lowered lowerLoop(Lowering& lowering, Expr const& expr)
    {
        auto& code = lowering.code();
        auto const& rule = *loopRuleOf(expr);
        auto const representations = rule.state(lowering, expr);
        if (!representations)
            return std::unexpected { representations.error() };
        auto locals = std::vector<Temporary> {};
        auto state = std::vector<LocalStorage> {};
        for (auto const& representation: *representations)
        {
            locals.push_back(code.temporary(representation.value));
            state.emplace_back(locals.back().local(), representation);
        }

        auto const loop = LoopParts { .lowering = lowering, .expr = expr, .state = state };
        auto const body = expr.children.back();
        auto const iterate = [&](Label end) {
            if (rule.begin != nullptr)
                rule.begin(loop, end);
            return code.loop({}, [&](Label start) {
                return rule.enter(loop, end)
                    .and_then([&] {
                        if (rule.advance == nullptr)
                            return lowering.lowerLoopBody({ .end = end, .next = start }, body);
                        return code.block({}, [&](Label next) {
                            return lowering.lowerLoopBody({ .end = end, .next = next }, body);
                        });
                    })
                    .transform([&] {
                        if (rule.advance == nullptr)
                            code.branch(start);
                        else
                            rule.advance(loop, start);
                    });
            });
        };
        auto const evaluated = rule.evaluate != nullptr ? rule.evaluate(loop) : Lowered {};
        return evaluated.and_then(
            [&] { return lowering.countdown().duringLoop([&] { return code.block({}, iterate); }); });
    }

    template <typename Node>
    Lowered lowerLoopNode(Lowering& lowering, Expr const& expr, Node const& /*kind*/)
    {
        return lowerLoop(lowering, expr);
    }

    constexpr auto Rules = std::array {
        rule<WhileExpr, lowerLoopNode<WhileExpr>>(),
        rule<ForRangeExpr, lowerLoopNode<ForRangeExpr>>(),
        rule<ForListExpr, lowerLoopNode<ForListExpr>>(),
        rule<ForSeqExpr, lowerLoopNode<ForSeqExpr>>(),
    };
} // namespace

LoopRule const* loopRuleOf(Expr const& expr)
{
    auto const rules = std::span { LoopRules };
    auto const found = std::ranges::find(rules, expr.kind.index(), &LoopRule::kind);
    return found != rules.end() ? &*found : nullptr;
}

std::span<LoweringRule const> loopRules() noexcept
{
    return Rules;
}

} // namespace endo::codegen
