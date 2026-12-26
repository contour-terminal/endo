// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <functional>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <codegen/Counted.hpp>
#include <codegen/LastUses.hpp>
#include <codegen/Lowering.hpp>
#include <codegen/Numbers.hpp>
#include <codegen/Objects.hpp>

namespace endo::codegen
{

using namespace typedtree;
using enum wasm::Opcode;

namespace
{
    /// Where the first slot of an object is, see heap.wat.
    constexpr auto FirstSlot = uint32_t { 8 };
    /// How many slots an object can have that say whether they hold values.
    constexpr auto MostSlots = std::size_t { 16 };
    /// Smaller values are constants without an object.
    constexpr auto FirstAddress = uint32_t { 256 };
    /// The parts of a cell of a list.
    constexpr auto HeadSlot = std::size_t { 0 };
    constexpr auto TailSlot = std::size_t { 1 };

    Representation representationFor(Lowering& lowering, TypeId type)
    {
        auto representation = representationOf(lowering.module(), type);
        if (!representation)
            throw NotCountedYet { representation.error().message };
        return *std::move(representation);
    }

    Representation representationOfExpr(Lowering& lowering, ExprId id)
    {
        return representationFor(lowering, lowering.expr(id).type);
    }

    LastUses const& usesOf(Lowering const& lowering)
    {
        return lowering.lastUses();
    }

    /// Finds what is noted for an expression.
    template <typename Noted>
    Noted::mapped_type const* find(Noted const& noted, ExprId id)
    {
        auto const found = noted.find(id);
        return found != noted.end() ? &found->second : nullptr;
    }

    // ---- The heap

    void callHeap(Lowering& lowering, std::string_view name, bool hasResult)
    {
        auto& builder = lowering.module().builder();
        auto type = wasm::FuncType { .params = { wasm::I32 }, .results = {} };
        if (hasResult)
            type.results.push_back(wasm::I32);
        lowering.code().emit(Call, builder.importFunction("heap", name, builder.internType(type)));
    }

    void release(Lowering& lowering, Local value)
    {
        lowering.code().emit(LocalGet, value);
        callHeap(lowering, "release", false);
    }

    void keep(Lowering& lowering, Local value)
    {
        lowering.code().emit(LocalGet, value);
        callHeap(lowering, "keep", false);
    }

    void releaseLocal(Lowering& lowering, LocalId local)
    {
        auto const& storage = lowering.storageOf(local);
        if (storage.representation().layout != Layout::Counted)
            return;
        storage.read(lowering.code());
        callHeap(lowering, "release", false);
    }

    void releaseLocals(Lowering& lowering, Locals const* locals)
    {
        if (locals == nullptr)
            return;
        for (auto const local: *locals)
            releaseLocal(lowering, local);
    }

    /// Reads or writes a slot, whose object is on the stack, for a write with the value behind it.
    void accessSlot(Lowering& lowering, wasm::Opcode opcode, std::size_t slot)
    {
        lowering.module().useHeap();
        lowering.code().emitAccess(opcode, FirstSlot + (static_cast<uint32_t>(slot) * 8));
    }

    /// Turns the slot of the object on the stack into its value.
    void loadSlot(Lowering& lowering, Representation const& value, std::size_t slot)
    {
        auto& code = lowering.code();
        switch (value.layout)
        {
            case Layout::Nothing: code.emit(Drop); return;
            case Layout::Counted: accessSlot(lowering, I32Load, slot); return;
            case Layout::Unboxed: break;
            case Layout::Object:
            case Layout::Generic:
                throw NotCountedYet { "not supported yet: such a value inside of another one" };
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

    /// Stores the value on the stack into a slot of the object below it.
    void storeSlot(Lowering& lowering, Representation const& value, std::size_t slot)
    {
        auto& code = lowering.code();
        if (value.layout == Layout::Counted)
        {
            accessSlot(lowering, I32Store, slot);
            return;
        }
        if (value.layout != Layout::Unboxed)
            throw NotCountedYet { "not supported yet: such a value inside of another one" };
        // A slot is as counted.wat describes it, whatever is in it.
        switch (value.value.kind)
        {
            case wasm::ValueKind::I32: {
                auto const isSigned = value.runtimeType.starts_with("box_i");
                code.emit(isSigned ? I64ExtendI32S : I64ExtendI32U);
                break;
            }
            case wasm::ValueKind::F32:
                code.emit(I32ReinterpretF32);
                code.emit(I64ExtendI32U);
                break;
            case wasm::ValueKind::F64: code.emit(I64ReinterpretF64); break;
            default: break;
        }
        accessSlot(lowering, I64Store, slot);
    }

    /// Pushes a new object.
    /// @param number Its number, such as that of a case.
    /// @param values How its slots look. A slot can be Nothing, and then holds anything.
    /// @param pushValue Pushes the value of a slot.
    void pushObject(Lowering& lowering,
                    std::size_t number,
                    std::span<Representation const> values,
                    std::function<void(std::size_t)> const& pushValue)
    {
        if (values.size() > MostSlots || number >= FirstAddress)
            throw NotCountedYet { "not supported yet: a value with so many parts or cases" };
        auto info = static_cast<uint32_t>(values.size()) | (static_cast<uint32_t>(number) << 24);
        for (auto const slot: std::views::iota(std::size_t { 0 }, values.size()))
            info |= (values[slot].layout == Layout::Counted ? 0x100U : 0U) << slot;
        auto& code = lowering.code();
        auto const object = code.temporary(wasm::I32);
        code.constI32(static_cast<int32_t>(info));
        callHeap(lowering, "make", true);
        code.emit(LocalTee, object);
        code.emit(I32Eqz);
        code.ifThen([&] { code.emit(Unreachable); });
        for (auto const slot: std::views::iota(std::size_t { 0 }, values.size()))
        {
            if (values[slot].layout == Layout::Nothing)
                continue;
            code.emit(LocalGet, object);
            pushValue(slot);
            storeSlot(lowering, values[slot], slot);
        }
        code.emit(LocalGet, object);
    }

    /// The operands of a node, each in a local of its own.
    struct Operands
    {
        std::vector<Representation> representations;
        std::vector<std::optional<Temporary>> values; ///< Nothing for one without a value.
    };

    std::expected<Operands, CompileError> evaluate(Lowering& lowering, std::span<ExprId const> ids)
    {
        auto operands = Operands {};
        for (auto const id: ids)
        {
            if (auto lowered = lowering.lower(id); !lowered)
                return std::unexpected { std::move(lowered).error() };
            auto const& representation =
                operands.representations.emplace_back(representationOfExpr(lowering, id));
            auto& value = operands.values.emplace_back();
            if (representation.layout == Layout::Nothing)
                continue;
            value.emplace(lowering.code().temporary(representation.value));
            lowering.code().emit(LocalSet, *value);
        }
        return operands;
    }

    /// Pushes an object whose slots are the children of a node.
    Lowered pushWithChildren(Lowering& lowering, Expr const& expr, std::size_t number)
    {
        return evaluate(lowering, expr.children).transform([&](Operands const& operands) {
            pushObject(lowering, number, operands.representations, [&](std::size_t slot) {
                lowering.code().emit(LocalGet, *operands.values[slot]);
            });
        });
    }

    // ---- Locals

    Lowered lowerLocal(Lowering& lowering, Expr const& /*expr*/, LocalExpr const& local)
    {
        auto const id = lowering.current();
        auto const& storage = lowering.storageOf(local.local);
        auto& code = lowering.code();
        storage.read(code);
        if (storage.representation().layout != Layout::Counted
            || usesOf(lowering).uses.at(id) == LocalUse::Moves)
            return {};
        auto const value = code.temporary(wasm::I32);
        code.emit(LocalSet, value);
        keep(lowering, value);
        code.emit(LocalGet, value);
        return {};
    }

    /// Writes a node that gives a local a value, and releases the value if nobody uses it.
    template <LowerFunction Default>
    Lowered givesValue(Lowering& lowering, Expr const& expr)
    {
        auto const id = lowering.current();
        return Default(lowering, expr).transform([&] {
            if (!usesOf(lowering).unused.contains(id))
                return;
            if (auto const* const let = std::get_if<LetExpr>(&expr.kind))
                releaseLocal(lowering, let->local);
            else if (auto const* const assign = std::get_if<AssignExpr>(&expr.kind))
                if (auto const* const local = std::get_if<LocalRef>(&assign->target))
                    releaseLocal(lowering, local->local);
        });
    }

    Lowered lowerAssignTo(Lowering& lowering, Expr const& expr)
    {
        auto const& assign = std::get<AssignExpr>(expr.kind);
        if (!std::holds_alternative<LocalRef>(assign.target)
            && representationOfExpr(lowering, expr.children.front()).layout == Layout::Counted)
            throw NotCountedYet { "not supported yet: a change of a top-level value" };
        return givesValue<collectedRule<AssignExpr>>(lowering, expr);
    }

    /// The signature of a function type, with all of its arguments at once.
    struct Signature
    {
        std::vector<Representation> parameters;
        Representation result;
    };

    Signature signatureFor(Lowering& lowering, TypeId id)
    {
        auto signature = Signature {};
        auto const& types = lowering.module().tree().types();
        while (auto const* const function = std::get_if<FunctionType>(&types[id]))
        {
            signature.parameters.push_back(representationFor(lowering, function->parameter));
            id = function->result;
        }
        signature.result = representationFor(lowering, id);
        return signature;
    }

    Lowered lowerTopLevel(Lowering& lowering, Expr const& expr, TopLevelExpr const& topLevel)
    {
        auto& module = lowering.module();
        auto const id = topLevel.target.binding;
        if (auto const* const function = std::get_if<Function>(&module.tree().binding(id).definition))
        {
            if (signatureFor(lowering, expr.type).parameters.size() != function->params.size())
                throw NotCountedYet { "not supported yet: a function value that returns a function" };
            lowering.code().emit(RefFunc, module.function(id).function);
            return {};
        }
        return collectedRule<TopLevelExpr>(lowering, expr).transform([&] {
            if (representationFor(lowering, expr.type).layout != Layout::Counted)
                return;
            // It lives as long as the program.
            auto const value = lowering.code().temporary(wasm::I32);
            lowering.code().emit(LocalSet, value);
            keep(lowering, value);
            lowering.code().emit(LocalGet, value);
        });
    }

    // ---- Making values

    Lowered lowerTuple(Lowering& lowering, Expr const& expr, TupleExpr const& /*kind*/)
    {
        return pushWithChildren(lowering, expr, 0);
    }

    Lowered lowerCase(Lowering& lowering, Expr const& expr, CaseExpr const& kind)
    {
        if (kind.name == "::")
            return pushWithChildren(lowering, expr, 0);
        auto const forms = formsOf(lowering.module(), expr.type);
        auto const form = std::ranges::find(forms, kind.name, &ObjectForm::caseName);
        if (form == forms.end())
            throw BuilderMisuse { "a type lacks one of its cases" };
        if (!expr.children.empty())
            return pushWithChildren(lowering, expr, form->caseNumber);
        if (form->caseNumber >= FirstAddress)
            throw NotCountedYet { "not supported yet: a type with so many cases" };
        lowering.code().constI32(static_cast<int32_t>(form->caseNumber));
        return {};
    }

    Lowered lowerList(Lowering& lowering, Expr const& expr, ListExpr const& /*kind*/)
    {
        return evaluate(lowering, expr.children).transform([&](Operands const& operands) {
            auto& code = lowering.code();
            auto const list = code.temporary(wasm::I32);
            code.constI32(0);
            code.emit(LocalSet, list);
            for (auto const index:
                 std::views::iota(std::size_t { 0 }, operands.values.size()) | std::views::reverse)
            {
                auto const parts = std::array {
                    operands.representations[index],
                    Representation {
                        .layout = Layout::Counted, .value = wasm::I32, .runtimeType = CountedType },
                };
                pushObject(lowering, 0, parts, [&](std::size_t slot) {
                    code.emit(LocalGet, slot == HeadSlot ? operands.values[index]->local() : list.local());
                });
                code.emit(LocalSet, list);
            }
            code.emit(LocalGet, list);
        });
    }

    // ---- Taking values apart

    using PushValue = std::function<void()>;

    /// Writes the code of patterns. The value is only looked at, so nothing is counted until the arm is
    /// chosen.
    class CountedPatterns
    {
      public:
        explicit CountedPatterns(Lowering& lowering) noexcept:
            _lowering { lowering }, _code { lowering.code() }
        {
        }

        /// @param id The pattern.
        /// @param pushValue Pushes the value.
        /// @param fail Where to go if it does not match.
        Lowered match(PatternId id, PushValue const& pushValue, Label fail)
        {
            auto const& pattern = _lowering.module().tree().pattern(id);
            auto const scope = _code.within(pattern.range, InstructionRole::Work);
            if (std::holds_alternative<WildcardPattern>(pattern.kind))
                return {};
            if (auto const* const bind = std::get_if<BindPattern>(&pattern.kind))
                return this->bind(bind->local, bind->name, pattern.type, pushValue);
            if (auto const* const as = std::get_if<AsPattern>(&pattern.kind))
                return this->bind(as->local, as->name, pattern.type, pushValue).and_then([&] {
                    return match(pattern.children.front(), pushValue, fail);
                });
            if (auto const* const literal = std::get_if<LiteralPattern>(&pattern.kind))
                return matchLiteral(pattern, *literal, pushValue, fail);
            if (std::holds_alternative<TuplePattern>(pattern.kind))
                return matchSlots(pattern, pushValue, fail);
            if (std::holds_alternative<ConsPattern>(pattern.kind))
                return failIfConstant(pushValue, fail).and_then([&] {
                    return matchSlots(pattern, pushValue, fail);
                });
            if (std::holds_alternative<ListPattern>(pattern.kind))
                return matchList(pattern, pushValue, fail);
            if (auto const* const which = std::get_if<CasePattern>(&pattern.kind))
                return matchCase(pattern, *which, pushValue, fail);
            throw NotCountedYet { std::format("not supported yet: the pattern '{}'",
                                              nodeInfo(pattern.kind).name) };
        }

        /// @return The locals that the patterns so far have bound to counted values.
        [[nodiscard]] Locals const& bound() const noexcept { return _bound; }

      private:
        Lowered bind(LocalId local, std::string_view name, TypeId type, PushValue const& pushValue)
        {
            auto const representation = representationFor(_lowering, type);
            if (representation.layout == Layout::Counted)
                _bound.insert(local);
            return _lowering.declareLocal(local, name, representation).write(_code, [&] {
                pushValue();
                return Lowered {};
            });
        }

        Lowered matchLiteral(Pattern const& pattern,
                             LiteralPattern const& literal,
                             PushValue const& pushValue,
                             Label fail)
        {
            if (std::holds_alternative<UnitExpr>(literal.value))
                return {};
            auto const number = numberOf(_lowering, pattern.type);
            if (!number)
                throw NotCountedYet { "not supported yet: a pattern with a literal that is no number" };
            pushValue();
            auto const expr = Expr {
                .kind = std::visit([](auto const& value) { return ExprKind { value }; }, literal.value),
                .type = pattern.type,
                .range = pattern.range,
                .children = {},
                .marks = {},
            };
            return _lowering.lower(expr).transform([&] {
                emitComparison(_code, *number, CompareOp::Eq);
                _code.emit(I32Eqz);
                _code.branchIf(fail);
            });
        }

        /// Goes on only if the value has an object.
        Lowered failIfConstant(PushValue const& pushValue, Label fail)
        {
            pushValue();
            _code.emit(I32Eqz);
            _code.branchIf(fail);
            return {};
        }

        /// Matches the slots of an object with the children of a pattern.
        Lowered matchSlots(Pattern const& pattern, PushValue const& pushValue, Label fail)
        {
            for (auto const slot: std::views::iota(std::size_t { 0 }, pattern.children.size()))
                if (auto matched = matchSlot(pattern.children[slot], pushValue, slot, fail); !matched)
                    return matched;
            return {};
        }

        Lowered matchSlot(PatternId id, PushValue const& pushObject, std::size_t slot, Label fail)
        {
            auto const& pattern = _lowering.module().tree().pattern(id);
            if (std::holds_alternative<WildcardPattern>(pattern.kind))
                return {};
            auto const representation = representationFor(_lowering, pattern.type);
            auto const push = [&] {
                pushObject();
                loadSlot(_lowering, representation, slot);
            };
            if (std::holds_alternative<BindPattern>(pattern.kind) || representation.layout == Layout::Nothing)
                return match(id, push, fail);
            // It can be looked at several times.
            auto const value = _code.temporary(representation.value);
            push();
            _code.emit(LocalSet, value);
            return match(id, [&] { _code.emit(LocalGet, value); }, fail);
        }

        Lowered matchList(Pattern const& pattern, PushValue const& pushValue, Label fail)
        {
            auto const rest = _code.temporary(wasm::I32);
            pushValue();
            _code.emit(LocalSet, rest);
            auto const pushRest = [&] {
                _code.emit(LocalGet, rest);
            };
            for (auto const child: pattern.children)
            {
                auto matched = failIfConstant(pushRest, fail).and_then([&] {
                    return matchSlot(child, pushRest, HeadSlot, fail);
                });
                if (!matched)
                    return matched;
                pushRest();
                accessSlot(_lowering, I32Load, TailSlot);
                _code.emit(LocalSet, rest);
            }
            pushRest();
            _code.branchIf(fail);
            return {};
        }

        Lowered matchCase(Pattern const& pattern,
                          CasePattern const& kind,
                          PushValue const& pushValue,
                          Label fail)
        {
            auto const forms = formsOf(_lowering.module(), pattern.type);
            auto const form = std::ranges::find(forms, kind.name, &ObjectForm::caseName);
            if (form == forms.end())
                throw BuilderMisuse { "a type lacks one of its cases" };
            if (pattern.children.empty())
            {
                pushValue();
                _code.constI32(static_cast<int32_t>(form->caseNumber));
                _code.emit(I32Ne);
                _code.branchIf(fail);
                return {};
            }
            if (forms.size() > 1)
            {
                // One without an object is another case, since this one has fields.
                pushValue();
                _code.constI32(static_cast<int32_t>(FirstAddress));
                _code.emit(I32LtU);
                _code.branchIf(fail);
                pushValue();
                _lowering.module().useHeap();
                _code.emitAccess(I32Load, 4);
                _code.constI32(24);
                _code.emit(I32ShrU);
                _code.constI32(static_cast<int32_t>(form->caseNumber));
                _code.emit(I32Ne);
                _code.branchIf(fail);
            }
            return matchSlots(pattern, pushValue, fail);
        }

        Lowering& _lowering;
        FunctionBuilder& _code;
        Locals _bound;
    };

    /// The value of a `match` while its arms are tried.
    struct Subject
    {
        Representation representation;
        std::optional<Temporary> value;

        void push(Lowering& lowering) const
        {
            if (value)
                lowering.code().emit(LocalGet, *value);
        }

        void end(Lowering& lowering) const
        {
            if (representation.layout == Layout::Counted)
                release(lowering, *value);
        }
    };

    Lowered lowerArm(
        Lowering& lowering, Subject const& subject, Arm const& arm, Representation const& result, Label done)
    {
        auto& code = lowering.code();
        return code.block({}, [&](Label next) {
            auto patterns = CountedPatterns { lowering };
            return patterns.match(
                               arm.pattern, [&] { subject.push(lowering); }, next)
                .and_then([&] {
                    // The arm is chosen, or its guard decides. What the names stand for gets another user,
                    // unless the arm would only release it.
                    auto const first = arm.guard.value_or(arm.body);
                    auto const* const released = find(usesOf(lowering).atStart, first);
                    auto passed = Locals {};
                    for (auto const local: patterns.bound())
                    {
                        if (released != nullptr && released->contains(local))
                        {
                            passed.insert(local);
                            continue;
                        }
                        lowering.storageOf(local).read(code);
                        callHeap(lowering, "keep", false);
                    }
                    lowering.passAtStart(std::move(passed));
                    if (!arm.guard)
                        return Lowered {};
                    return lowering.lower(*arm.guard).transform([&] {
                        code.emit(I32Eqz);
                        code.ifThen([&] {
                            releaseLocals(lowering, find(usesOf(lowering).whenRefused, *arm.guard));
                            code.branch(next);
                        });
                    });
                })
                .and_then([&] {
                    subject.end(lowering);
                    return lowering.lowerAs(arm.body, result);
                })
                .transform([&] { code.branch(done); });
        });
    }

    Lowered lowerMatch(Lowering& lowering, Expr const& expr, MatchExpr const& match)
    {
        auto& code = lowering.code();
        auto const id = expr.children.front();
        auto subject =
            Subject { .representation = representationOfExpr(lowering, id), .value = std::nullopt };
        return lowering.lower(id).and_then([&] {
            if (subject.representation.layout != Layout::Nothing)
            {
                subject.value.emplace(code.temporary(subject.representation.value));
                code.emit(LocalSet, *subject.value);
            }
            auto const result = representationFor(lowering, expr.type);
            return code.block(shapeOf(result), [&](Label done) {
                for (auto const& arm: match.arms)
                    if (auto lowered = lowerArm(lowering, subject, arm, result, done); !lowered)
                        return lowered;
                // A valid tree has an arm for every value.
                code.emit(Unreachable);
                return Lowered {};
            });
        });
    }

    // ---- Paths

    Lowered lowerAnd(Lowering& lowering, Expr const& expr, AndExpr const& /*kind*/)
    {
        auto const id = lowering.current();
        return lowering.lower(expr.children[0]).and_then([&] {
            return lowering.code().ifElse(
                wasm::I32,
                [&] { return lowering.lower(expr.children[1]); },
                [&] {
                    releaseLocals(lowering, find(usesOf(lowering).whenSkipped, id));
                    lowering.code().constI32(0);
                });
        });
    }

    Lowered lowerOr(Lowering& lowering, Expr const& expr, OrExpr const& /*kind*/)
    {
        auto const id = lowering.current();
        return lowering.lower(expr.children[0]).and_then([&] {
            return lowering.code().ifElse(
                wasm::I32,
                [&] {
                    releaseLocals(lowering, find(usesOf(lowering).whenSkipped, id));
                    lowering.code().constI32(1);
                },
                [&] { return lowering.lower(expr.children[1]); });
        });
    }

    /// Whether a `break` leaves a loop with this body.
    bool canBreak(Tree const& tree, ExprId id)
    {
        auto const& expr = tree.expr(id);
        if (std::holds_alternative<BreakExpr>(expr.kind))
            return true;
        auto const isOther =
            std::holds_alternative<WhileExpr>(expr.kind) || std::holds_alternative<ForRangeExpr>(expr.kind);
        if (isOther || std::holds_alternative<LambdaExpr>(expr.kind))
            return false;
        auto const inArm = [&](Arm const& arm) {
            return canBreak(tree, arm.body) || (arm.guard && canBreak(tree, *arm.guard));
        };
        return std::ranges::any_of(expr.children, [&](ExprId child) { return canBreak(tree, child); })
               || std::ranges::any_of(armsOf(expr), inArm);
    }

    template <typename Loop>
    Lowered lowerLoop(Lowering& lowering, Expr const& expr)
    {
        auto const id = lowering.current();
        auto const* const skipped = find(usesOf(lowering).whenSkipped, id);
        // Both ways end at the same place, where nobody can tell which one it was.
        if (skipped != nullptr && canBreak(lowering.module().tree(), expr.children.back()))
            throw NotCountedYet { "not supported yet: a loop with 'break' and a value that ends with it" };
        return collectedRule<Loop>(lowering, expr).transform([&] { releaseLocals(lowering, skipped); });
    }

    template <typename Exit>
    Lowered lowerExit(Lowering& lowering, Expr const& expr)
    {
        auto const id = lowering.current();
        for (auto const operand: usesOf(lowering).leftBehind.at(id))
            if (representationOfExpr(lowering, operand).layout == Layout::Counted)
                throw NotCountedYet { "not supported yet: a way out of an expression that has made values" };
        return collectedRule<Exit>(lowering, expr);
    }

    // ---- Functions

    Lowered lowerLambda(Lowering& lowering, Expr const& expr, LambdaExpr const& lambda)
    {
        if (!lambda.captures.empty())
            throw NotCountedYet { "not supported yet: a function value that uses names from outside" };
        auto& module = lowering.module();
        auto const signature = signatureFor(lowering, expr.type);
        if (signature.parameters.size() != lambda.params.size())
            throw NotCountedYet { "not supported yet: a function value that returns a function" };
        return requireChecked(lambda.notChecked, expr.range).and_then([&] {
            auto& builder = module.builder();
            auto& code = builder.addFunction(
                builder.internType(signatureOf(signature.parameters, signature.result)), "lambda");
            code.at(expr.range);
            auto body = Lowering { module, code, signature.result };
            auto position = uint32_t { 0 };
            for (auto const& [param, representation]: std::views::zip(lambda.params, signature.parameters))
            {
                auto const place = representation.layout == Layout::Nothing
                                       ? LocalStorage::Place {}
                                       : LocalStorage::Place { code.parameter(position++) };
                body.bind(param.local, LocalStorage { place, representation });
            }
            return body.lowerAs(expr.children.front(), signature.result).transform([&] {
                if (code.ranges().empty())
                    code.leaveEmpty();
                lowering.code().emit(RefFunc, code.ref());
            });
        });
    }

    Lowered lowerCallIndirect(Lowering& lowering, Expr const& expr, CallIndirectExpr const& call)
    {
        auto& code = lowering.code();
        auto const callee = expr.children.front();
        auto const type = lowering.expr(callee).type;
        auto const signature = signatureFor(lowering, type);
        if (signature.parameters.size() + 1 != expr.children.size())
            throw NotCountedYet {
                "not supported yet: a function value that gets only some of its arguments"
            };
        return lowering.lower(callee).and_then([&] {
            auto const function = code.temporary(representationFor(lowering, type).value);
            code.emit(LocalSet, function);
            return lowering.lowerAll(std::span { expr.children }.subspan(1)).transform([&] {
                code.emit(LocalGet, function);
                auto const signatureType = lowering.module().builder().internType(
                    signatureOf(signature.parameters, signature.result));
                if (call.position == CallPosition::Tail && signature.result == lowering.result())
                    lowering.countdown().leave([&] { code.emit(ReturnCallRef, signatureType); });
                else
                    lowering.countdown().call([&] { code.emit(CallRef, signatureType); });
            });
        });
    }

    Lowered lowerCallDirect(Lowering& lowering, Expr const& expr)
    {
        auto const& call = std::get<CallDirectExpr>(expr.kind);
        if (!std::holds_alternative<TopLevelRef>(call.target))
        {
            // Those are made for collected values.
            auto const isOther = [&](TypeId type) {
                auto const& found = lowering.module().tree().types()[type];
                return std::holds_alternative<FunctionType>(found)
                       || representationFor(lowering, type).layout == Layout::Counted;
            };
            if (isOther(expr.type) || std::ranges::any_of(expr.children, isOther, [&](ExprId id) {
                    return lowering.expr(id).type;
                }))
                throw NotCountedYet { "not supported yet: a function of the library with such a value" };
        }
        return collectedRule<CallDirectExpr>(lowering, expr);
    }

    Lowered lowerCompare(Lowering& lowering, Expr const& expr)
    {
        if (representationOfExpr(lowering, expr.children.front()).layout == Layout::Counted)
            throw NotCountedYet { "not supported yet: a comparison of such values" };
        return collectedRule<CompareExpr>(lowering, expr);
    }

    Lowered lowerBlock(Lowering& lowering, Expr const& expr, BlockExpr const& block)
    {
        if (!block.cleanup.empty())
            throw NotCountedYet { "not supported yet: a value that is closed at the end" };
        return collectedRule<BlockExpr>(lowering, expr);
    }

    /// What is not here yet is refused.
    template <typename Node>
    Lowered refuse(Lowering& /*lowering*/, Expr const& expr)
    {
        return notSupported(nodeInfo(expr.kind).name, expr.range);
    }

    /// A rule for a whole node, whatever its kind has.
    template <typename Node, LowerFunction Function>
    constexpr LoweringRule rowFor()
    {
        return { .kind = KindPosition<Node>, .lower = Function };
    }

    template <typename Node>
    constexpr LoweringRule refused()
    {
        return rowFor<Node, refuse<Node>>();
    }

    constexpr auto Rules = std::array {
        rule<LocalExpr, lowerLocal>(),
        rowFor<LetExpr, givesValue<collectedRule<LetExpr>>>(),
        rowFor<AssignExpr, lowerAssignTo>(),
        rule<TopLevelExpr, lowerTopLevel>(),
        rule<TupleExpr, lowerTuple>(),
        rule<CaseExpr, lowerCase>(),
        rule<ListExpr, lowerList>(),
        rule<BlockExpr, lowerBlock>(),
        rule<MatchExpr, lowerMatch>(),
        rule<AndExpr, lowerAnd>(),
        rule<OrExpr, lowerOr>(),
        rowFor<WhileExpr, lowerLoop<WhileExpr>>(),
        rowFor<ForRangeExpr, lowerLoop<ForRangeExpr>>(),
        rowFor<BreakExpr, lowerExit<BreakExpr>>(),
        rowFor<ContinueExpr, lowerExit<ContinueExpr>>(),
        rule<LambdaExpr, lowerLambda>(),
        rule<CallIndirectExpr, lowerCallIndirect>(),
        rowFor<CallDirectExpr, lowerCallDirect>(),
        rowFor<CompareExpr, lowerCompare>(),
        refused<ImportExpr>(),
        refused<BuiltinExpr>(),
        refused<PartialExpr>(),
        refused<LetRecExpr>(),
        refused<IndexExpr>(),
        refused<NewRefExpr>(),
        refused<ReadRefExpr>(),
        refused<WriteRefExpr>(),
        refused<ForListExpr>(),
        refused<ForSeqExpr>(),
        refused<RecordExpr>(),
        refused<UpdateRecordExpr>(),
        refused<FieldExpr>(),
        refused<LazyExpr>(),
        refused<SeqExpr>(),
        refused<YieldExpr>(),
        refused<YieldAllExpr>(),
        refused<TryWithExpr>(),
        refused<TryFinallyExpr>(),
        refused<ExitWithExpr>(),
        refused<CommandExpr>(),
    };
} // namespace

std::span<LoweringRule const> countedRules() noexcept
{
    return Rules;
}

void releaseAtStart(Lowering& lowering, ExprId path)
{
    auto const passed = lowering.takePassed();
    auto const* const released = find(usesOf(lowering).atStart, path);
    if (released == nullptr)
        return;
    for (auto const local: *released)
        if (!passed.contains(local))
            releaseLocal(lowering, local);
}

} // namespace endo::codegen
