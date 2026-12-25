// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <codegen/Lowering.hpp>

/// Calls that run functions on other threads, and locks: see "Copies for other threads" and "Threads" in
/// threads.wat.
///
/// Each thread has a store of its own, with the same modules. So a function goes there as the number of the
/// place that it is given at, and what it uses from outside goes as a copy. For each such place, a module
/// exports
///
/// - `thread#N`, a function that takes that copy and gives the function value, and
/// - `thread#N#kinds`, all kinds of objects that can cross there.

namespace endo::codegen
{

using namespace typedtree;
using enum wasm::Opcode;

namespace
{
    /// What a function uses from outside.
    struct Used
    {
        /// The locals of the function around it, with their types.
        std::vector<std::pair<LocalId, TypeId>> locals;
        std::set<BindingId> values; ///< The values of the top level, also those that other functions use.
    };

    /// Finds what a function uses from outside.
    class UsedFinder
    {
      public:
        explicit UsedFinder(Tree const& tree): _tree { tree } {}

        /// @param function A `fun`, or the name of a function.
        [[nodiscard]] Used of(Expr const& function) &&
        {
            if (auto const* const lambda = std::get_if<LambdaExpr>(&function.kind))
                _captured = std::set(lambda->captures.begin(), lambda->captures.end());
            look(function);
            lookAtPending();
            // The locals of another function have the same numbers. So those come once the function is done.
            _captured.clear();
            while (!_bodies.empty())
            {
                _pending.push_back(_bodies.back());
                _bodies.pop_back();
                lookAtPending();
            }
            return std::move(_used);
        }

      private:
        void lookAtPending()
        {
            while (!_pending.empty())
            {
                auto const next = _pending.back();
                _pending.pop_back();
                look(_tree.expr(next));
            }
        }

        void look(Expr const& expr)
        {
            // What closes a value is called as well, although no call of it is written.
            if (auto const* const block = std::get_if<BlockExpr>(&expr.kind))
                for (auto const& each: block->cleanup)
                    use(each.close);
            if (auto const* const local = std::get_if<LocalExpr>(&expr.kind);
                local != nullptr && _captured.erase(local->local) > 0)
                _used.locals.emplace_back(local->local, expr.type);
            if (auto const* const name = std::get_if<TopLevelExpr>(&expr.kind))
                use(name->target.binding);
            if (auto const* const call = std::get_if<CallDirectExpr>(&expr.kind))
                use(call->target);
            if (auto const* const partial = std::get_if<PartialExpr>(&expr.kind))
                use(partial->target);
            _pending.append_range(expr.children);
            for (auto const& arm: armsOf(expr))
            {
                if (arm.guard)
                    _pending.push_back(*arm.guard);
                _pending.push_back(arm.body);
            }
            if (auto const* const command = std::get_if<CommandExpr>(&expr.kind))
                _pending.append_range(operandsOf(*command));
        }

        void use(Target const& target)
        {
            if (auto const* const own = std::get_if<TopLevelRef>(&target))
                use(own->binding);
        }

        void use(BindingId binding)
        {
            if (!_seen.insert(binding).second)
                return;
            if (auto const* const function = std::get_if<Function>(&_tree.binding(binding).definition))
                _bodies.push_back(function->body);
            // Those of a module are made anew in each store.
            else if (_tree.kind() != FileKind::Module)
                _used.values.insert(binding);
        }

        Tree const& _tree;
        Used _used;
        std::set<LocalId> _captured; ///< Those whose type is not known yet.
        std::set<BindingId> _seen;
        std::vector<ExprId> _pending;
        std::vector<ExprId> _bodies; ///< Those of the other functions that it calls.
    };

    /// Finds all kinds of objects that values of some types can be made of.
    class Kinds
    {
      public:
        explicit Kinds(ModuleContext& module): _module { module } {}

        void add(TypeId id)
        {
            auto const& tree = _module.tree();
            auto const& type = tree.types()[id];
            if (std::holds_alternative<TupleType>(type) || std::holds_alternative<OptionType>(type)
                || std::holds_alternative<ResultType>(type))
                addForms(id);
            if (auto const* const named = std::get_if<NamedType>(&type);
                named != nullptr && named->module == BuiltinModule
                && (named->name == "Lock" || named->name == "Connection"))
            {
                // Only its number crosses. What it stands for stays with the host.
                keep(opaqueForm(_module, named->name));
                return;
            }
            // Where its elements are is written like a number, see threads.wat.
            if (auto const* const named = std::get_if<NamedType>(&type);
                named != nullptr && named->module == BuiltinModule
                && (named->name == "Buffer" || named->name == "Atomic"))
                return;
            if (auto const* const named = std::get_if<NamedType>(&type);
                named != nullptr && _seen.emplace(named->module, named->name).second)
            {
                addForms(id);
                // What stands for its type variables is added below.
                for (auto const& form: fieldsOf(*tree.findTypeDecl(named->module, named->name)))
                    add(form);
            }
            for (auto const part: partsOf(type))
                add(part);
        }

        /// @return The forms, always in the same order.
        [[nodiscard]] std::span<ObjectForm const> forms() const noexcept { return _forms; }

      private:
        void addForms(TypeId id)
        {
            for (auto& form: formsOf(_module, id))
                keep(std::move(form));
        }

        void keep(ObjectForm form)
        {
            auto key = std::tuple {
                form.module.value_or(std::string {}), form.typeName, form.caseName, form.fieldNames.size()
            };
            if (_known.insert(std::move(key)).second)
                _forms.push_back(std::move(form));
        }

        [[nodiscard]] static std::vector<TypeId> fieldsOf(TypeDecl const& declaration)
        {
            auto types = std::vector<TypeId> {};
            if (auto const* const record = std::get_if<RecordDecl>(&declaration.definition))
                types.append_range(record->fields | std::views::transform(&Field::type));
            if (auto const* const alternatives = std::get_if<UnionDecl>(&declaration.definition))
                for (auto const& each: alternatives->cases)
                    types.append_range(each.fields | std::views::transform(&Field::type));
            return types;
        }

        ModuleContext& _module;
        std::vector<ObjectForm> _forms;
        std::set<std::tuple<std::string, std::string, std::string, std::size_t>> _known;
        std::set<std::pair<std::string, std::string>> _seen; ///< The declared types.
    };

    /// Adds the global that says how another store makes the objects of these kinds.
    std::expected<GlobalRef, CompileError> defineKinds(ModuleContext& module, Kinds const& kinds)
    {
        struct Row
        {
            GlobalRef descriptor;
            FunctionRef pack;
            bool isBuiltin = false;
        };

        auto rows = std::vector<Row> {};
        for (auto const& form: kinds.forms())
        {
            auto const descriptor = module.objects().descriptor(form);
            if (!descriptor)
                return std::unexpected { descriptor.error() };
            rows.push_back({ .descriptor = *descriptor,
                             .pack = module.objects().pack(form.layout),
                             .isBuiltin = !form.module || *form.module == BuiltinModule });
        }
        auto const kind = module.threadsType("kind");
        auto const type = module.threadsType("kinds");
        return module.builder().addGlobal(
            wasm::GlobalType { .type = refTo(type) }, [&](ExpressionBuilder& value) {
                for (auto const& row: rows)
                {
                    value.emit(GlobalGet, row.descriptor);
                    value.emit(RefFunc, row.pack);
                    value.constI32(row.isBuiltin ? 1 : 0);
                    value.emit(StructNew, kind);
                }
                value.emit(ArrayNewFixed, type, static_cast<uint32_t>(rows.size()));
            });
    }

    /// A function that goes to other threads.
    struct Place
    {
        uint32_t number = 0; ///< Its number among those of the module.
        GlobalRef kinds {};  ///< The kinds of objects that can cross.
        Used used;           ///< What it uses from outside.
    };

    /// Exports what other stores need to make a function.
    /// @param function A `fun`, or the name of a function.
    std::expected<Place, CompileError> exportFunction(Lowering& lowering, ExprId function)
    {
        auto& module = lowering.module();
        auto const& tree = module.tree();
        auto const& expr = lowering.expr(function);
        auto used = UsedFinder { tree }.of(expr);

        auto kinds = Kinds { module };
        for (auto const& [local, type]: used.locals)
            kinds.add(type);
        for (auto const value: used.values)
            kinds.add(tree.binding(value).type);
        auto const& type = std::get<FunctionType>(tree.types()[expr.type]);
        kinds.add(type.parameter);
        kinds.add(type.result);
        auto const table = defineKinds(module, kinds);
        if (!table)
            return std::unexpected { table.error() };
        auto const number = module.addThreadPlace();

        auto const made = representationOf(module, expr.type);
        if (!made)
            return std::unexpected { made.error() };
        auto const anyArray = wasm::ValueType { .kind = wasm::ValueKind::Ref,
                                                .nullable = wasm::Nullable::No,
                                                .heap = { .kind = wasm::AbstractHeapType::Array } };
        auto& code = module.builder().addFunction(module.builder().internType(wasm::FuncType {
                                                      .params = { anyArray }, .results = { made->value } }),
                                                  std::format("thread#{}", number));
        code.at(expr.range);
        auto maker = Lowering { module, code, *made };
        auto const held = code.temporary(refTo(module.runtimeType("arguments")));
        code.emit(LocalGet, code.parameter(0));
        code.emit(GlobalGet, *table);
        maker.call(module.threadsFunction("copied_in"));
        code.emit(LocalSet, held);
        auto next = int32_t { 0 };
        auto const take = [&](LocalStorage const& storage) {
            auto const index = next++;
            if (storage.representation().layout == Layout::Nothing)
                return Lowered {};
            return storage.write(code, [&] {
                code.emit(LocalGet, held);
                code.constI32(index);
                code.emit(ArrayGet, module.runtimeType("arguments"));
                changeRepresentation(module, code, GenericRepresentation, storage.representation());
                return Lowered {};
            });
        };
        for (auto const& [local, localType]: used.locals)
        {
            auto const representation = representationOf(module, localType);
            if (!representation)
                return std::unexpected { representation.error() };
            if (auto taken = take(maker.declareLocal(local, {}, *representation)); !taken)
                return std::unexpected { taken.error() };
        }
        for (auto const value: used.values)
            if (auto taken = take(module.value(value)); !taken)
                return std::unexpected { taken.error() };
        if (auto lowered = maker.lower(function); !lowered)
            return std::unexpected { lowered.error() };

        module.builder().exportAs(std::format("thread#{}", number), code.ref());
        module.builder().exportAs(std::format("thread#{}#kinds", number), *table);
        return Place { .number = number, .kinds = *table, .used = std::move(used) };
    }

    /// Begins a work for a function, and pushes its number.
    std::expected<Place, CompileError> begin(Lowering& lowering, ExprId function)
    {
        auto place = exportFunction(lowering, function);
        if (!place)
            return place;
        auto& module = lowering.module();
        auto& code = lowering.code();
        auto const push = [&](LocalStorage const& storage) {
            storage.read(code);
            changeRepresentation(module, code, storage.representation(), GenericRepresentation);
        };
        code.emit(GlobalGet, module.moduleNumber());
        code.constI32(static_cast<int32_t>(place->number));
        for (auto const& [local, type]: place->used.locals)
            push(lowering.storageOf(local));
        for (auto const value: place->used.values)
            push(module.value(value));
        code.emit(ArrayNewFixed,
                  module.runtimeType("arguments"),
                  static_cast<uint32_t>(place->used.locals.size() + place->used.values.size()));
        code.emit(GlobalGet, place->kinds);
        lowering.call(module.threadsFunction("thread_start"));
        return place;
    }

    /// Lowers `Thread.map`.
    Lowered lowerMap(Lowering& lowering, Expr const& expr)
    {
        auto& module = lowering.module();
        auto& code = lowering.code();
        auto const representation = representationOf(module, lowering.expr(expr.children.at(1)).type);
        if (!representation)
            return std::unexpected { representation.error() };
        auto const list = code.temporary(representation->value);
        if (auto lowered = lowering.lower(expr.children.at(1)); !lowered)
            return lowered;
        code.emit(LocalSet, list);
        return begin(lowering, expr.children.at(0)).transform([&](Place const& place) {
            code.emit(GlobalGet, place.kinds);
            code.emit(LocalGet, list);
            lowering.call(module.threadsFunction("thread_map"));
        });
    }

    /// Lowers `Thread.each`.
    Lowered lowerEach(Lowering& lowering, Expr const& expr)
    {
        return lowerMap(lowering, expr).transform([&] { lowering.code().emit(Drop); });
    }

    /// Lowers `Thread.both`.
    Lowered lowerBoth(Lowering& lowering, Expr const& expr)
    {
        auto& module = lowering.module();
        auto& code = lowering.code();
        auto const form = formsOf(module, expr.type).front();
        auto const descriptor = module.objects().descriptor(form);
        if (!descriptor)
            return std::unexpected { descriptor.error() };
        return begin(lowering, expr.children.at(0)).and_then([&](Place const& left) {
            code.emit(GlobalGet, left.kinds);
            return begin(lowering, expr.children.at(1)).transform([&](Place const& right) {
                code.emit(GlobalGet, right.kinds);
                lowering.call(module.threadsFunction("thread_both"));
                auto const second = code.temporary(GenericValue);
                auto const first = code.temporary(GenericValue);
                code.emit(LocalSet, second);
                code.emit(LocalSet, first);
                code.emit(GlobalGet, *descriptor);
                code.emit(LocalGet, first);
                code.emit(LocalGet, second);
                code.emit(StructNew, form.layout.type);
            });
        });
    }

    /// Lowers `Thread.serve`.
    Lowered lowerServe(Lowering& lowering, Expr const& expr)
    {
        auto& module = lowering.module();
        auto& code = lowering.code();
        auto const count = code.temporary(wasm::ValueType { .kind = wasm::ValueKind::I64 });
        auto const next = code.temporary(refTo(module.runtimeType("function")));
        if (auto lowered = lowering.lower(expr.children.at(0)); !lowered)
            return lowered;
        code.emit(LocalSet, count);
        if (auto lowered = lowering.lower(expr.children.at(1)); !lowered)
            return lowered;
        code.emit(LocalSet, next);
        return begin(lowering, expr.children.at(2)).transform([&](Place const& place) {
            code.emit(GlobalGet, place.kinds);
            code.emit(LocalGet, count);
            code.emit(LocalGet, next);
            lowering.call(module.threadsFunction("thread_serve"));
        });
    }

    // ---- Locks

    /// Pushes the kinds of objects that a lock guards.
    /// @param lock The type of the lock.
    Lowered pushKinds(Lowering& lowering, TypeId lock)
    {
        auto& module = lowering.module();
        auto kinds = Kinds { module };
        kinds.add(std::get<NamedType>(module.tree().types()[lock]).arguments.front());
        return defineKinds(module, kinds).transform([&](GlobalRef table) {
            lowering.code().emit(GlobalGet, table);
        });
    }

    /// Lowers `Lock.make` and `Lock.at`.
    /// @param value The position of what the lock guards, behind the level if there is one.
    Lowered lowerLock(Lowering& lowering, Expr const& expr, std::size_t value)
    {
        if (value == 0)
            lowering.code().constI64(0);
        else if (auto lowered = lowering.lower(expr.children.front()); !lowered)
            return lowered;
        return lowering.lowerAs(expr.children.at(value), GenericRepresentation)
            .and_then([&] { return pushKinds(lowering, expr.type); })
            .transform([&] { lowering.call(lowering.module().threadsFunction("lock_make")); });
    }

    Lowered lowerLockMake(Lowering& lowering, Expr const& expr)
    {
        return lowerLock(lowering, expr, 0);
    }

    Lowered lowerLockAt(Lowering& lowering, Expr const& expr)
    {
        return lowerLock(lowering, expr, 1);
    }

    /// Lowers a call of a function of the runtime module with a lock and a function.
    Lowered lowerUse(Lowering& lowering, Expr const& expr, std::string_view function)
    {
        auto& module = lowering.module();
        return lowering.lowerAll(expr.children)
            .and_then([&] { return pushKinds(lowering, lowering.expr(expr.children.front()).type); })
            .and_then([&] { return representationOf(module, expr.type); })
            .transform([&](Representation const& wanted) {
                lowering.call(module.threadsFunction(function));
                changeRepresentation(module, lowering.code(), GenericRepresentation, wanted);
            });
    }

    Lowered lowerLockRead(Lowering& lowering, Expr const& expr)
    {
        return lowerUse(lowering, expr, "lock_read");
    }

    Lowered lowerLockChange(Lowering& lowering, Expr const& expr)
    {
        return lowerUse(lowering, expr, "lock_change");
    }

    constexpr auto BuiltinRules = std::to_array<BuiltinRule>({
        { .name = "Lock.at", .lower = lowerLockAt },
        { .name = "Lock.change", .lower = lowerLockChange },
        { .name = "Lock.make", .lower = lowerLockMake },
        { .name = "Lock.read", .lower = lowerLockRead },
        { .name = "Thread.both", .lower = lowerBoth },
        { .name = "Thread.each", .lower = lowerEach },
        { .name = "Thread.map", .lower = lowerMap },
        { .name = "Thread.serve", .lower = lowerServe },
    });
} // namespace

std::span<BuiltinRule const> threadBuiltins() noexcept
{
    return BuiltinRules;
}

} // namespace endo::codegen
