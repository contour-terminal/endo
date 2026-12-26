// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <codegen/Counted.hpp>
#include <codegen/CountedValues.hpp>
#include <codegen/Crossing.hpp>
#include <codegen/LastUses.hpp>
#include <codegen/Lowering.hpp>
#include <codegen/ThreadPlaces.hpp>
#include <codegen/TypeDescriptions.hpp>

namespace endo::codegen
{

using namespace typedtree;
using enum wasm::Opcode;

namespace
{
    /// The module of countedThreads.wat.
    constexpr auto Home = std::string_view { "counted_threads" };

    /// A number that is no value of the source.
    constexpr auto PlainNumber =
        Representation { .layout = Layout::Unboxed, .value = wasm::I32, .runtimeType = "box_u32" };

    /// How the runtime of today has a slot.
    constexpr auto SlotAsNumber =
        Representation { .layout = Layout::Unboxed, .value = wasm::I64, .runtimeType = "box_i64" };

    /// Calls a function of countedThreads.wat, whose arguments are on the stack.
    void callHome(Lowering& lowering, std::string_view name, wasm::FuncType const& type)
    {
        auto& builder = lowering.module().builder();
        auto const function = builder.importFunction(Home, name, builder.internType(type));
        lowering.countdown().call([&] { lowering.code().emit(Call, function); });
    }

    /// The table of kinds of objects. Only numbers cross, so it is empty.
    GlobalRef noKinds(ModuleContext& module)
    {
        auto const type = module.threadsType("kinds");
        return module.sharedGlobal(
            "no kinds", wasm::GlobalType { .type = refTo(type) }, [&](ExpressionBuilder& it) {
                it.emit(ArrayNewFixed, type, uint32_t { 0 });
            });
    }

    /// Replaces a box of the runtime on the stack with the value whose slot it holds.
    void unbox(Lowering& lowering, Representation const& wanted)
    {
        auto& code = lowering.code();
        changeRepresentation(lowering.module(), code, GenericRepresentation, SlotAsNumber);
        changeRepresentation(lowering.module(), code, SlotRepresentation, wanted);
    }

    /// Pushes a box with a copy of a value, which is lent.
    void pushBoxedCopy(Lowering& lowering,
                       TypeId type,
                       Representation const& representation,
                       std::optional<Local> value)
    {
        pushCopy(lowering, type, representation, value);
        changeRepresentation(lowering.module(), lowering.code(), SlotAsNumber, GenericRepresentation);
    }

    /// Lowers an expression into a local.
    struct Evaluated
    {
        Representation representation;
        std::optional<Temporary> value; ///< Nothing for one without a value.

        [[nodiscard]] std::optional<Local> local() const
        {
            return value ? std::optional { value->local() } : std::nullopt;
        }
    };

    std::expected<Evaluated, CompileError> evaluate(Lowering& lowering, ExprId id)
    {
        auto result =
            Evaluated { .representation = representationOfExpr(lowering, id), .value = std::nullopt };
        return lowering.lower(id).transform([&] {
            if (result.representation.layout != Layout::Nothing)
            {
                result.value.emplace(lowering.code().temporary(result.representation.value));
                lowering.code().emit(LocalSet, *result.value);
            }
            return std::move(result);
        });
    }

    void end(Lowering& lowering, Evaluated const& operand)
    {
        if (operand.value)
            release(lowering, operand.representation, *operand.value);
    }

    /// A work that has begun.
    struct Work
    {
        Temporary number;  ///< Its number.
        Temporary luggage; ///< See countedThreads.wat.
    };

    /// What a function uses from outside, in the order of the luggage.
    struct Item
    {
        TypeId type {};
        Representation representation;
        std::variant<LocalId, BindingId> source;
    };

    std::vector<Item> itemsOf(Lowering& lowering, Used const& used)
    {
        auto const& tree = lowering.module().tree();
        auto items = std::vector<Item> {};
        for (auto const& [local, type]: used.locals)
            items.push_back(
                { .type = type, .representation = representationFor(lowering, type), .source = local });
        for (auto const value: used.values)
        {
            auto const type = tree.binding(value).type;
            items.push_back(
                { .type = type, .representation = representationFor(lowering, type), .source = value });
        }
        return items;
    }

    /// Releases the captures of a function that it has got as copies, or those that it has not.
    void releaseCaptures(Lowering& lowering, ExprId function, LocalUse use)
    {
        auto const* const lambda = std::get_if<LambdaExpr>(&lowering.expr(function).kind);
        if (lambda == nullptr)
            return;
        auto const& uses = lowering.lastUses().captures.at(function);
        for (auto const& [local, each]: std::views::zip(lambda->captures, uses))
            if (each == use)
                releaseLocal(lowering, local);
    }

    /// Exports the function that makes the function value on another thread.
    /// @return Its number among those of the module.
    std::expected<uint32_t, CompileError> exportMaker(Lowering& lowering,
                                                      ExprId function,
                                                      std::span<Item const> items)
    {
        auto& module = lowering.module();
        auto& builder = module.builder();
        auto const& expr = lowering.expr(function);
        auto const number = module.addThreadPlace();
        auto const anyArray = wasm::ValueType { .kind = wasm::ValueKind::Ref,
                                                .nullable = wasm::Nullable::No,
                                                .heap = { .kind = wasm::AbstractHeapType::Array } };
        auto& code = builder.addFunction(
            builder.internType(wasm::FuncType { .params = { anyArray },
                                                .results = { refTo(module.runtimeType("function")) } }),
            std::format("thread#{}", number));
        code.at(expr.range);
        auto maker = Lowering { module, code, Representation {} };
        auto const luggage = code.local(wasm::I32);
        code.emit(LocalGet, code.parameter(0));
        code.emit(GlobalGet, noKinds(module));
        maker.call(module.threadsFunction("copied_in"));
        code.constI32(0);
        code.emit(ArrayGet, module.runtimeType("arguments"));
        unbox(maker, CountedRepresentation);
        code.emit(LocalSet, luggage);

        for (auto const& [index, item]: std::views::enumerate(items))
        {
            if (item.representation.layout == Layout::Nothing)
                continue;
            auto const value = code.temporary(item.representation.value);
            code.emit(LocalGet, luggage);
            loadSlot(maker, item.representation, static_cast<std::size_t>(index) + 1);
            code.emit(LocalSet, value);
            auto const pushValue = [&] {
                pushCopy(maker, item.type, item.representation, value.local());
                changeRepresentation(module, code, SlotRepresentation, item.representation);
                return Lowered {};
            };
            auto const* const local = std::get_if<LocalId>(&item.source);
            auto const storage = local != nullptr ? maker.declareLocal(*local, {}, item.representation)
                                                  : module.value(std::get<BindingId>(item.source));
            // The thread has what an earlier call has left there.
            if (local == nullptr && canHaveUsers(item.representation))
            {
                auto const old = code.temporary(item.representation.value);
                storage.read(code);
                code.emit(LocalSet, old);
                release(maker, item.representation, old);
            }
            if (auto written = storage.write(code, pushValue); !written)
                return std::unexpected { std::move(written).error() };
        }
        auto const made = code.temporary(wasm::I32);
        if (auto lowered = maker.lower(function); !lowered)
            return std::unexpected { std::move(lowered).error() };
        code.emit(LocalSet, made);
        // Nothing else is in this function, so it is done with those that it still has.
        releaseCaptures(maker, function, LocalUse::Copies);
        code.emit(LocalGet, luggage);
        code.emit(LocalGet, made);
        callHome(maker, "note_function", { .params = { wasm::I32, wasm::I32 }, .results = {} });
        pushBridge(maker, expr.type, made, Bridge::Thread);

        builder.exportAs(std::format("thread#{}", number), code.ref());
        builder.exportAs(std::format("thread#{}#kinds", number), noKinds(module));
        return number;
    }

    /// Begins a work for a function.
    std::expected<Work, CompileError> begin(Lowering& lowering, ExprId function)
    {
        auto& module = lowering.module();
        auto& code = lowering.code();
        auto const items = itemsOf(lowering, usedFrom(module.tree(), lowering.expr(function)));
        requireClosed(lowering, lowering.expr(function).type);
        for (auto const& item: items)
            requireClosed(lowering, item.type);
        return exportMaker(lowering, function, items).transform([&](uint32_t place) {
            auto copies = std::vector<std::optional<Temporary>> {};
            auto slots = std::vector { PlainNumber };
            for (auto const& item: items)
            {
                slots.push_back(item.representation);
                auto& copy = copies.emplace_back();
                if (item.representation.layout == Layout::Nothing)
                    continue;
                auto const* const local = std::get_if<LocalId>(&item.source);
                auto const storage = local != nullptr ? lowering.storageOf(*local)
                                                      : module.value(std::get<BindingId>(item.source));
                auto const value = code.temporary(item.representation.value);
                storage.read(code);
                code.emit(LocalSet, value);
                pushCopy(lowering, item.type, item.representation, value.local());
                changeRepresentation(module, code, SlotRepresentation, item.representation);
                copy.emplace(code.temporary(item.representation.value));
                code.emit(LocalSet, *copy);
            }
            releaseCaptures(lowering, function, LocalUse::Moves);

            auto work = Work { .number = code.temporary(wasm::I32), .luggage = code.temporary(wasm::I32) };
            pushObject(lowering, 0, slots, [&](std::size_t slot) {
                if (slot == 0)
                    code.constI32(0);
                else
                    code.emit(LocalGet, *copies[slot - 1]);
            });
            code.emit(LocalSet, work.luggage);
            code.emit(GlobalGet, module.moduleNumber());
            code.constI32(static_cast<int32_t>(place));
            code.emit(LocalGet, work.luggage);
            changeRepresentation(module, code, CountedRepresentation, SlotRepresentation);
            changeRepresentation(module, code, SlotAsNumber, GenericRepresentation);
            code.emit(ArrayNewFixed, module.runtimeType("arguments"), uint32_t { 1 });
            code.emit(GlobalGet, noKinds(module));
            lowering.call(module.threadsFunction("thread_start"));
            code.emit(LocalSet, work.number);
            return work;
        });
    }

    /// Ends what a work has used, once no call of it runs any more.
    void end(Lowering& lowering, Work const& work)
    {
        lowering.code().emit(LocalGet, work.luggage);
        callHome(lowering, "end_luggage", { .params = { wasm::I32 }, .results = {} });
    }

    Representation resultOf(Lowering& lowering, ExprId function)
    {
        auto const& type =
            std::get<FunctionType>(lowering.module().tree().types()[lowering.expr(function).type]);
        return representationFor(lowering, type.result);
    }

    Lowered lowerMap(Lowering& lowering, Expr const& expr)
    {
        auto& module = lowering.module();
        auto& code = lowering.code();
        auto const function = expr.children.at(0);
        auto const id = expr.children.at(1);
        auto const element = std::get<ListType>(module.tree().types()[lowering.expr(id).type]).element;
        // First, so that nothing can fail between the start of a work and its end.
        return evaluate(lowering, id).and_then([&](Evaluated const& list) {
            return begin(lowering, function).transform([&](Work const& work) {
                code.emit(LocalGet, work.number);
                code.emit(GlobalGet, noKinds(module));
                code.emit(LocalGet, *list.value);
                pushDescription(lowering, element);
                code.constI32(canHaveUsers(resultOf(lowering, function)) ? 1 : 0);
                callHome(lowering,
                         "map",
                         { .params = { wasm::I32,
                                       refTo(module.threadsType("kinds")),
                                       wasm::I32,
                                       wasm::I32,
                                       wasm::I32 },
                           .results = { wasm::I32 } });
                end(lowering, work);
                end(lowering, list);
            });
        });
    }

    Lowered lowerEach(Lowering& lowering, Expr const& expr)
    {
        return lowerMap(lowering, expr).transform([&] {
            auto const results = lowering.code().temporary(wasm::I32);
            lowering.code().emit(LocalSet, results);
            release(lowering, results);
        });
    }

    Lowered lowerBoth(Lowering& lowering, Expr const& expr)
    {
        auto& module = lowering.module();
        auto& code = lowering.code();
        auto const representations =
            std::array { resultOf(lowering, expr.children.at(0)), resultOf(lowering, expr.children.at(1)) };
        return begin(lowering, expr.children.at(0)).and_then([&](Work const& left) {
            return begin(lowering, expr.children.at(1)).transform([&](Work const& right) {
                for (auto const* const work: { &left, &right })
                {
                    code.emit(LocalGet, work->number);
                    code.emit(GlobalGet, noKinds(module));
                }
                lowering.call(module.threadsFunction("thread_both"));
                auto results = std::vector<Temporary> {};
                for ([[maybe_unused]] auto const& each: representations)
                {
                    results.push_back(code.temporary(GenericValue));
                    code.emit(LocalSet, results.back());
                }
                end(lowering, left);
                end(lowering, right);
                pushObject(lowering, 0, representations, [&](std::size_t slot) {
                    // The second one was on top.
                    code.emit(LocalGet, results.at(1 - slot));
                    unbox(lowering, representations.at(slot));
                });
            });
        });
    }

    Lowered lowerServe(Lowering& lowering, Expr const& expr)
    {
        auto& module = lowering.module();
        auto& code = lowering.code();
        return evaluate(lowering, expr.children.at(0)).and_then([&](Evaluated const& count) {
            return evaluate(lowering, expr.children.at(1)).and_then([&](Evaluated const& next) {
                return begin(lowering, expr.children.at(2)).transform([&](Work const& work) {
                    code.emit(LocalGet, work.number);
                    code.emit(GlobalGet, noKinds(module));
                    code.emit(LocalGet, *count.value);
                    pushBridge(lowering, lowering.expr(expr.children.at(1)).type, *next.value, Bridge::Next);
                    lowering.call(module.threadsFunction("thread_serve"));
                    end(lowering, work);
                    end(lowering, next);
                });
            });
        });
    }

    // ---- Locks

    /// @param position Where what the lock guards is among the arguments. The level is in front of it, if
    /// there is one.
    Lowered lowerLock(Lowering& lowering, Expr const& expr, std::size_t position)
    {
        auto& module = lowering.module();
        auto& code = lowering.code();
        auto const id = expr.children.at(position);
        auto const level = code.temporary(wasm::I64);
        if (position == 0)
            code.constI64(0);
        else if (auto lowered = lowering.lower(expr.children.front()); !lowered)
            return lowered;
        code.emit(LocalSet, level);
        return evaluate(lowering, id).transform([&](Evaluated const& value) {
            code.emit(LocalGet, level);
            pushBoxedCopy(lowering, lowering.expr(id).type, value.representation, value.local());
            code.emit(GlobalGet, noKinds(module));
            lowering.call(module.threadsFunction("lock_make"));
            replaceWithCounted(lowering, expr.type);
            end(lowering, value);
        });
    }

    /// Lowers `Lock.read` and `Lock.change`.
    Lowered lowerUse(Lowering& lowering, Expr const& expr, std::string_view name, Bridge bridge)
    {
        auto& module = lowering.module();
        auto& code = lowering.code();
        auto const lock = expr.children.at(0);
        auto const function = expr.children.at(1);
        return evaluate(lowering, lock).and_then([&](Evaluated const& taken) {
            return evaluate(lowering, function).transform([&](Evaluated const& used) {
                code.emit(LocalGet, *taken.value);
                replaceWithCollected(lowering, lowering.expr(lock).type);
                pushBridge(lowering, lowering.expr(function).type, *used.value, bridge);
                code.emit(GlobalGet, noKinds(module));
                lowering.call(module.threadsFunction(name));
                unbox(lowering, representationFor(lowering, expr.type));
                end(lowering, used);
            });
        });
    }

    constexpr auto Rules = std::to_array<BuiltinRule>({
        { .name = "Lock.at", .lower = [](Lowering& it, Expr const& expr) { return lowerLock(it, expr, 1); } },
        { .name = "Lock.change",
          .lower = [](Lowering& it,
                      Expr const& expr) { return lowerUse(it, expr, "lock_change", Bridge::LockChange); } },
        { .name = "Lock.make",
          .lower = [](Lowering& it, Expr const& expr) { return lowerLock(it, expr, 0); } },
        { .name = "Lock.read",
          .lower = [](Lowering& it,
                      Expr const& expr) { return lowerUse(it, expr, "lock_read", Bridge::LockRead); } },
        { .name = "Thread.both", .lower = lowerBoth },
        { .name = "Thread.each", .lower = lowerEach },
        { .name = "Thread.map", .lower = lowerMap },
        { .name = "Thread.serve", .lower = lowerServe },
    });
} // namespace

std::optional<Lowered> lowerCountedThreads(Lowering& lowering, Expr const& expr)
{
    auto const* const reference = std::get_if<BuiltinRef>(&std::get<CallDirectExpr>(expr.kind).target);
    if (reference == nullptr)
        return std::nullopt;
    auto const rules = std::span { Rules };
    auto const rule = std::ranges::find(rules, reference->name, &BuiltinRule::name);
    return rule != rules.end() ? std::optional { rule->lower(lowering, expr) } : std::nullopt;
}

} // namespace endo::codegen
