// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <variant>
#include <vector>

#include <codegen/Counted.hpp>
#include <codegen/CountedSequences.hpp>
#include <codegen/CountedValues.hpp>
#include <codegen/LastUses.hpp>
#include <codegen/Lowering.hpp>

namespace endo::codegen
{

using namespace typedtree;
using enum wasm::Opcode;

namespace
{
    /// The slots that each frame has.
    constexpr auto NextSlot = std::size_t { 0 };
    constexpr auto PositionSlot = std::size_t { 1 };
    constexpr auto ElementSlot = std::size_t { 2 };
    constexpr auto FirstOwnSlot = std::size_t { 3 };

    /// A number that is no value of the source.
    constexpr auto PlainNumber =
        Representation { .layout = Layout::Unboxed, .value = wasm::I32, .runtimeType = "box_u32" };

    /// Gets a frame, and gives one or 0.
    wasm::FuncType nextSignature()
    {
        return { .params = { wasm::I32 }, .results = { wasm::I32 } };
    }

    /// Pushes a value of all zeros.
    void pushZero(Lowering& lowering, Representation const& representation)
    {
        lowering.code().constI64(0);
        changeRepresentation(lowering.module(), lowering.code(), SlotRepresentation, representation);
    }

    /// Pushes the number of the code of an object whose slot 0 has it.
    void pushCode(Lowering& lowering, Local object)
    {
        lowering.code().emit(LocalGet, object);
        loadSlot(lowering, PlainNumber, NextSlot);
        lowering.module().builder().importTable("counted", "functions");
    }

    bool isPause(Expr const& expr)
    {
        return std::holds_alternative<YieldExpr>(expr.kind)
               || std::holds_alternative<YieldAllExpr>(expr.kind);
    }
} // namespace

SequenceCode::SequenceCode(Lowering& lowering, ExprId body, Representation const& element):
    _lowering { lowering }, _body { body }, _element { element }
{
    findPauses(body);
    findLast(body);
}

void SequenceCode::findPauses(ExprId id)
{
    auto const& expr = _lowering.expr(id);
    if (std::holds_alternative<SeqExpr>(expr.kind) || std::holds_alternative<LambdaExpr>(expr.kind)
        || std::holds_alternative<LazyExpr>(expr.kind))
        return;
    // From 1, since 0 says that the function runs.
    auto const first = _pauseCount + 1;
    if (isPause(expr))
        ++_pauseCount;
    for (auto const child: expr.children)
        findPauses(child);
    for (auto const& arm: armsOf(expr))
        findPauses(arm.body);
    if (auto const count = _pauseCount + 1 - first; count > 0)
        _pauses.emplace(id, Pauses { .first = first, .count = count });
}

void SequenceCode::findLast(ExprId id)
{
    _last.insert(id);
    auto const& expr = _lowering.expr(id);
    if (std::holds_alternative<BlockExpr>(expr.kind) && !expr.children.empty())
        findLast(expr.children.back());
    else if (std::holds_alternative<IfExpr>(expr.kind))
        std::ranges::for_each(expr.children | std::views::drop(1), [&](ExprId child) { findLast(child); });
    else if (std::holds_alternative<MatchExpr>(expr.kind))
        for (auto const& arm: armsOf(expr))
            findLast(arm.body);
}

void SequenceCode::pushIsRunning()
{
    _lowering.code().emit(LocalGet, _goesOnAt.value());
    _lowering.code().emit(I32Eqz);
}

Lowered SequenceCode::whenRunning(std::function<Lowered()> const& write)
{
    pushIsRunning();
    return _lowering.code().ifThen([&] { return write(); });
}

void SequenceCode::pushGoesOnIn(ExprId id)
{
    auto& code = _lowering.code();
    auto const found = _pauses.find(id);
    if (found == _pauses.end())
    {
        code.constI32(0);
        return;
    }
    code.emit(LocalGet, _goesOnAt.value());
    code.constI32(static_cast<int32_t>(found->second.first));
    code.emit(I32Sub);
    code.constI32(static_cast<int32_t>(found->second.count));
    code.emit(I32LtU);
}

void SequenceCode::remember(Local local, Representation const& representation)
{
    _remembered.emplace_back(local, representation);
}

void SequenceCode::forget(std::size_t count)
{
    _remembered.resize(_remembered.size() - count, _remembered.front());
}

std::size_t SequenceCode::slotOf(Local local, Representation const& representation)
{
    auto const& code = _lowering.code();
    auto const known = std::ranges::find_if(
        _slots, [&](Slot const& slot) { return code.indexOf(slot.local) == code.indexOf(local); });
    auto const index = static_cast<std::size_t>(known - _slots.begin());
    if (known == _slots.end())
        _slots.emplace_back(local, representation, Owner::Function);
    return FirstOwnSlot + index;
}

void SequenceCode::store(Local local, Representation const& representation)
{
    auto const slot = slotOf(local, representation);
    _lowering.code().emit(LocalGet, _lowering.code().parameter(0));
    _lowering.code().emit(LocalGet, local);
    storeSlot(_lowering, representation, slot);
}

void SequenceCode::pause(ExprId id, std::optional<Local> value)
{
    auto& code = _lowering.code();
    auto const frame = code.parameter(0);
    if (value)
    {
        code.emit(LocalGet, frame);
        code.emit(LocalGet, *value);
        storeSlot(_lowering, _element, ElementSlot);
    }
    for (auto const local: _lowering.lastUses().whenAbandoned.at(id).locals)
    {
        auto const& storage = _lowering.storageOf(local);
        if (auto const place = storage.local())
            store(*place, storage.representation());
    }
    for (auto const& [local, representation]: _remembered)
        store(local, representation);
    code.emit(LocalGet, frame);
    code.constI32(static_cast<int32_t>(_pauses.at(id).first));
    storeSlot(_lowering, PlainNumber, PositionSlot);
    code.emit(LocalGet, frame);
    _lowering.countdown().leave([&] { code.emit(Return); });
}

void SequenceCode::goOn()
{
    _lowering.code().constI32(0);
    _lowering.code().emit(LocalSet, _goesOnAt.value());
}

void SequenceCode::handOver()
{
    auto& code = _lowering.code();
    auto const other = code.temporary(wasm::I32);
    code.emit(LocalSet, other);
    release(_lowering, code.parameter(0));
    code.emit(LocalGet, other);
    pushCode(_lowering, other);
    auto const signature = _lowering.module().builder().internType(nextSignature());
    _lowering.countdown().leave([&] { code.emitCallOfTable(ReturnCallIndirect, signature); });
}

void SequenceCode::fetchAll()
{
    auto& code = _lowering.code();
    auto const frame = code.parameter(0);
    for (auto const& [index, slot]: std::views::enumerate(_slots))
    {
        auto const position = FirstOwnSlot + static_cast<std::size_t>(index);
        code.emit(LocalGet, frame);
        loadSlot(_lowering, slot.representation, position);
        code.emit(LocalSet, slot.local);
        if (slot.owner == Owner::Frame || !canHaveUsers(slot.representation))
            continue;
        // It moves, so the frame must not end it.
        code.emit(LocalGet, frame);
        pushZero(_lowering, slot.representation);
        storeSlot(_lowering, slot.representation, position);
    }
}

void SequenceCode::end()
{
    auto& code = _lowering.code();
    release(_lowering, code.parameter(0));
    code.constI32(0);
    _lowering.countdown().leave([&] { code.emit(Return); });
}

Lowered SequenceCode::write(std::span<LocalId const> captures,
                            std::span<Representation const> representations,
                            std::size_t descriptions)
{
    auto& code = _lowering.code();
    _goesOnAt = code.local(wasm::I32);
    auto const isFetched = code.local(wasm::I32);
    // Known first, as a debugger needs them for the captures, but behind those in the frame.
    auto known = std::vector<Local> {};
    for ([[maybe_unused]] auto const index: std::views::iota(std::size_t { 0 }, descriptions))
        known.push_back(code.local(wasm::I32));
    _lowering.setDescriptions(known);
    for (auto const& [local, representation]: std::views::zip(captures, representations))
        if (auto const place = _lowering.declareLocal(local, {}, representation).local())
            _slots.emplace_back(*place, representation, Owner::Frame);
    for (auto const local: known)
        _slots.emplace_back(local, PlainNumber, Owner::Frame);

    // What the frame holds is only known when the body is written, so that is fetched behind it.
    return _lowering.countdown()
        .duringLoop([&] {
            return code.loop({}, [&](Label start) {
                return code
                    .block({},
                           [&](Label fetch) {
                               code.emit(LocalGet, isFetched);
                               code.emit(I32Eqz);
                               code.branchIf(fetch);
                               return _lowering.lower(_body).transform([&] { end(); });
                           })
                    .transform([&] {
                        fetchAll();
                        code.emit(LocalGet, code.parameter(0));
                        loadSlot(_lowering, PlainNumber, PositionSlot);
                        code.emit(LocalSet, *_goesOnAt);
                        code.constI32(1);
                        code.emit(LocalSet, isFetched);
                        code.branch(start);
                    });
            });
        })
        .transform([&] { code.emit(Unreachable); });
}

std::vector<Representation> SequenceCode::slots() const
{
    auto all = std::vector { PlainNumber, PlainNumber, _element };
    for (auto const& slot: _slots)
        all.push_back(slot.representation);
    return all;
}

// ---- Loops

SequenceCode* pausingIn(Lowering& lowering, ExprId id)
{
    auto* const sequence = lowering.sequence();
    return sequence != nullptr && sequence->canPauseIn(id) ? sequence : nullptr;
}

Lowered unlessGoingOn(Lowering& lowering, ExprId id, std::function<Lowered()> const& write)
{
    auto* const sequence = pausingIn(lowering, id);
    return sequence != nullptr ? sequence->whenRunning(write) : write();
}

LoopState::LoopState(Lowering& lowering, ExprId loop):
    _lowering { lowering }, _sequence { pausingIn(lowering, loop) }
{
}

LoopState::~LoopState()
{
    if (_count > 0)
        _sequence->forget(_count);
}

Local LoopState::add(Representation const& representation)
{
    auto& code = _lowering.code();
    if (_sequence == nullptr)
    {
        _temporaries.push_back(code.temporary(representation.value));
        return _temporaries.back().local();
    }
    // One of its own, since all are fetched at once.
    auto const local = code.local(representation.value);
    _sequence->remember(local, representation);
    ++_count;
    return local;
}

// ---- Making and using them

Lowered pushCountedFrame(Lowering& start, std::span<LocalId const> captures, ExprId body, TypeId element)
{
    auto& module = start.module();
    auto& builder = module.builder();
    auto& code =
        builder.addFunction(builder.internType(nextSignature()), std::format("{}#next", start.code().name()));
    code.at(start.expr(body).range);
    // No statement has a value like a frame, so none is taken for the end of the function.
    auto next = Lowering { module, code, CountedRepresentation };
    auto sequence = SequenceCode { next, body, representationFor(start, element) };
    next.setSequence(&sequence);
    auto const representations =
        captures | std::views::transform([&](LocalId id) { return start.storageOf(id).representation(); })
        | std::ranges::to<std::vector>();
    auto const descriptions = std::vector<Local> { start.descriptions().begin(), start.descriptions().end() };
    return sequence.write(captures, representations, descriptions.size()).transform([&] {
        // In the order of write().
        auto known = std::vector<Local> {};
        for (auto const id: captures)
            if (auto const place = start.storageOf(id).local())
                known.push_back(*place);
        known.insert(known.end(), descriptions.begin(), descriptions.end());
        auto const slots = sequence.slots();
        pushObject(start, 0, slots, [&](std::size_t slot) {
            if (slot == NextSlot)
                pushNumberOf(start, code.ref());
            else if (slot >= FirstOwnSlot && slot - FirstOwnSlot < known.size())
                start.code().emit(LocalGet, known[slot - FirstOwnSlot]);
            else
                pushZero(start, slots[slot]);
        });
    });
}

void startSequence(Lowering& lowering)
{
    auto& code = lowering.code();
    auto const sequence = code.temporary(wasm::I32);
    code.emit(LocalTee, sequence);
    pushCode(lowering, sequence);
    auto const signature = lowering.module().builder().internType(slotSignature(0));
    lowering.countdown().call([&] { code.emitCallOfTable(CallIndirect, signature); });
    changeRepresentation(lowering.module(), code, SlotRepresentation, CountedRepresentation);
}

void advanceSequence(Lowering& lowering, Local frame)
{
    auto& code = lowering.code();
    code.emit(LocalGet, frame);
    pushCode(lowering, frame);
    auto const signature = lowering.module().builder().internType(nextSignature());
    lowering.countdown().call([&] { code.emitCallOfTable(CallIndirect, signature); });
    code.emit(LocalSet, frame);
}

void takeElement(Lowering& lowering, Local frame, Representation const& element)
{
    if (element.layout == Layout::Nothing)
        return;
    auto& code = lowering.code();
    code.emit(LocalGet, frame);
    loadSlot(lowering, element, ElementSlot);
    if (!canHaveUsers(element))
        return;
    code.emit(LocalGet, frame);
    pushZero(lowering, element);
    storeSlot(lowering, element, ElementSlot);
}

} // namespace endo::codegen
