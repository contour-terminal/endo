// SPDX-License-Identifier: Apache-2.0
#include <core/Overloaded.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <memory>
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
#include <codegen/CountedValues.hpp>
#include <codegen/Crossing.hpp>
#include <codegen/Objects.hpp>
#include <codegen/TypeDescriptions.hpp>

namespace endo::codegen
{

using namespace typedtree;
using enum wasm::Opcode;

/// What the runtime does with the function values that it gets.
enum class FunctionUse : uint8_t
{
    DuringCall, ///< It calls them until it returns.
    Forever,    ///< It keeps them as long as the program runs.
    Shown,      ///< It only shows them, also a `ref`, a `lazy` or a `seq`.
};

/// The function values that a call hands to the runtime.
struct FunctionsForRuntime
{
    FunctionUse use = FunctionUse::DuringCall; ///< What becomes of them.
    std::vector<Temporary> given;              ///< Where they are, with counted values.
};

namespace
{
    /// The field of a wrapped function value that has the counted one. The descriptions come behind it.
    constexpr auto WrappedField = uint32_t { 2 };

    /// A function of the host or the runtime that can get function values.
    struct FunctionTaker
    {
        std::string_view name; ///< Its name.
        FunctionUse use;       ///< What it does with them, as its declaration in Natives.endoi says.
    };

    /// Those of threads are not here: what a function value keeps is in the memory of one thread.
    constexpr auto FunctionTakers = std::to_array<FunctionTaker>({
        { .name = "time", .use = FunctionUse::DuringCall },
        { .name = "httpServe", .use = FunctionUse::DuringCall },
        { .name = "Completion.register", .use = FunctionUse::Forever },
        { .name = "Prompt.setFunction", .use = FunctionUse::Forever },
        { .name = "Prompt.show", .use = FunctionUse::Shown },
        { .name = "print", .use = FunctionUse::Shown },
        { .name = "println", .use = FunctionUse::Shown },
        { .name = "toText", .use = FunctionUse::Shown },
    });

    /// @return What a node does with function values; nothing if it cannot get any.
    std::optional<FunctionUse> functionUseOf(Expr const& expr)
    {
        auto const* const call = std::get_if<CallDirectExpr>(&expr.kind);
        auto const* const builtin = call != nullptr ? std::get_if<BuiltinRef>(&call->target) : nullptr;
        if (builtin == nullptr)
            return std::nullopt;
        auto const takers = std::span { FunctionTakers };
        auto const taker = std::ranges::find(takers, builtin->name, &FunctionTaker::name);
        return taker != takers.end() ? std::optional { taker->use } : std::nullopt;
    }

    /// Changes how the module writes code, for as long as this exists.
    class ModeScope
    {
      public:
        ModeScope(ModuleContext& module, ValueMode mode): _module { module }, _before { module.setMode(mode) }
        {
        }

        ~ModeScope() { static_cast<void>(_module.setMode(_before)); }

        ModeScope(ModeScope const&) = delete;
        ModeScope& operator=(ModeScope const&) = delete;
        ModeScope(ModeScope&&) = delete;
        ModeScope& operator=(ModeScope&&) = delete;

      private:
        ModuleContext& _module;
        ValueMode _before;
    };

    /// A type of a declaration, with what its variables stand for.
    struct Bound
    {
        TypeId id {}; ///< The type.
        /// One type for each variable; null for a type of the function under construction.
        std::shared_ptr<std::vector<Bound> const> around;
        /// The number of the type variable of the function under construction that it is, if it is one.
        std::optional<uint32_t> variable = std::nullopt;
        /// Its parts, if they are not those that `id` has.
        std::shared_ptr<std::vector<Bound> const> parts = nullptr;
    };

    /// A form of a type, with the types of its fields.
    struct Case
    {
        ObjectForm form;           ///< The form, as collected values have it.
        std::vector<Bound> fields; ///< The types.
    };

    /// @return The type that @p bound stands for: one that is no variable, or one of the function under
    /// construction.
    Bound resolved(TypeTable const& types, Bound bound)
    {
        while (!bound.variable)
        {
            auto const* const variable = std::get_if<TypeVariable>(&types[bound.id]);
            if (variable == nullptr)
                break;
            if (bound.around == nullptr)
            {
                bound.variable = variable->index;
                break;
            }
            auto next = bound.around->at(variable->index);
            bound = std::move(next);
        }
        return bound;
    }

    /// @return The parts of a type, such as its type arguments; empty for one that has none.
    std::vector<Bound> partsOf(TypeTable const& types, Bound const& type)
    {
        if (type.parts != nullptr)
            return *type.parts;
        auto const of = [&](std::span<TypeId const> ids) {
            return ids | std::views::transform([&](TypeId id) {
                       return Bound { .id = id, .around = type.around };
                   })
                   | std::ranges::to<std::vector>();
        };
        return std::visit(core::Overloaded {
                              [&](ListType const& it) { return of(std::array { it.element }); },
                              [&](OptionType const& it) { return of(std::array { it.value }); },
                              [&](ResultType const& it) { return of(std::array { it.ok, it.error }); },
                              [&](TupleType const& it) { return of(it.elements); },
                              [&](NamedType const& it) { return of(it.arguments); },
                              [&](RefType const& it) { return of(std::array { it.value }); },
                              [&](LazyType const& it) { return of(std::array { it.value }); },
                              [](auto const&) { return std::vector<Bound> {}; },
                          },
                          types[type.id]);
    }

    /// Whether a type variable is anywhere in a type.
    bool hasTypeVariable(TypeTable const& types, TypeId type)
    {
        if (std::holds_alternative<TypeVariable>(types[type]))
            return true;
        if (auto const* const function = std::get_if<FunctionType>(&types[type]))
            return hasTypeVariable(types, function->parameter) || hasTypeVariable(types, function->result);
        if (auto const* const cell = std::get_if<RefType>(&types[type]))
            return hasTypeVariable(types, cell->value);
        return std::ranges::any_of(partsOf(types, { .id = type, .around = nullptr }),
                                   [&](Bound const& part) { return hasTypeVariable(types, part.id); });
    }

    /// Whether a type has a type variable of the function under construction inside.
    bool hasOpenParts(TypeTable const& types, Bound const& type)
    {
        auto const bound = resolved(types, type);
        return bound.variable || std::ranges::any_of(partsOf(types, bound), [&](Bound const& part) {
                   return hasOpenParts(types, part);
               });
    }

    /// The types of the fields of each case.
    std::vector<std::vector<Bound>> fieldsOf(Tree const& tree, Bound const& type)
    {
        auto parts = partsOf(tree.types(), type);
        return std::visit(
            core::Overloaded {
                [&](OptionType const&) { return std::vector<std::vector<Bound>> { std::move(parts), {} }; },
                [&](ResultType const&) {
                    return std::vector<std::vector<Bound>> { { parts.at(0) }, { parts.at(1) } };
                },
                [&](NamedType const& it) {
                    if (std::holds_alternative<OpaqueDecl>(tree.findTypeDecl(it.module, it.name)->definition))
                        return std::vector<std::vector<Bound>> {};
                    auto const inside = std::make_shared<std::vector<Bound> const>(std::move(parts));
                    auto fields = std::vector<std::vector<Bound>> {};
                    auto const add = [&](std::vector<Field> const& declared) {
                        auto& types = fields.emplace_back();
                        for (auto const& field: declared)
                            types.push_back({ .id = field.type, .around = inside });
                    };
                    auto const& definition = tree.findTypeDecl(it.module, it.name)->definition;
                    if (auto const* const record = std::get_if<RecordDecl>(&definition))
                        add(record->fields);
                    else
                        for (auto const& each: std::get<UnionDecl>(definition).cases)
                            add(each.fields);
                    return fields;
                },
                [&](auto const&) { return std::vector<std::vector<Bound>> { std::move(parts) }; },
            },
            tree.types()[type.id]);
    }

    /// Whether the runtime of today has the values of a type in another way than the counted ones.
    bool isBuffer(Type const& type)
    {
        auto const* const named = std::get_if<NamedType>(&type);
        return named != nullptr && named->module == BuiltinModule
               && (named->name == "Buffer" || named->name == "Atomic");
    }

    /// Which way a value crosses.
    enum class Direction : uint8_t
    {
        Collect, ///< To the runtime of today, which can show everything.
        Count,   ///< Back. A function or a cell cannot, as it would be another one.
    };

    /// Whether values of a type can cross.
    /// @param seen The declared types that are being looked at.
    bool canCross(Tree const& tree, Bound const& type, Direction direction, std::set<std::string>& seen)
    {
        auto const bound = resolved(tree.types(), type);
        auto const& what = tree.types()[bound.id];
        if (bound.variable || std::holds_alternative<PrimitiveType>(what))
            return true;
        if (std::holds_alternative<FunctionType>(what) || std::holds_alternative<RefType>(what)
            || std::holds_alternative<LazyType>(what) || std::holds_alternative<SeqType>(what))
        {
            if (direction == Direction::Count)
                return false;
            return std::ranges::all_of(partsOf(tree.types(), bound), [&](Bound const& part) {
                return canCross(tree, part, direction, seen);
            });
        }
        if (isBuffer(what))
            return direction == Direction::Collect;
        if (auto const* const named = std::get_if<NamedType>(&what);
            named != nullptr && !seen.insert(std::format("{}.{}", named->module, named->name)).second)
            return true;
        return std::ranges::all_of(fieldsOf(tree, bound), [&](std::vector<Bound> const& fields) {
            return std::ranges::all_of(
                fields, [&](Bound const& field) { return canCross(tree, field, direction, seen); });
        });
    }

    bool canHoldCell(Tree const& tree, Bound const& type, std::set<std::string>& seen)
    {
        auto const bound = resolved(tree.types(), type);
        auto const& what = tree.types()[bound.id];
        if (bound.variable || std::holds_alternative<RefType>(what)
            || std::holds_alternative<FunctionType>(what) || std::holds_alternative<LazyType>(what)
            || std::holds_alternative<SeqType>(what))
            return true;
        if (std::holds_alternative<PrimitiveType>(what) || isBuffer(what))
            return false;
        // The same type with other arguments: those are looked at where they are written.
        if (auto const* const named = std::get_if<NamedType>(&what);
            named != nullptr && !seen.insert(std::format("{}.{}", named->module, named->name)).second)
            return std::ranges::any_of(partsOf(tree.types(), bound),
                                       [&](Bound const& part) { return canHoldCell(tree, part, seen); });
        return std::ranges::any_of(fieldsOf(tree, bound), [&](std::vector<Bound> const& fields) {
            return std::ranges::any_of(fields,
                                       [&](Bound const& field) { return canHoldCell(tree, field, seen); });
        });
    }

    /// @return A name that only equal types have.
    std::string nameOf(TypeTable const& types, Bound const& type)
    {
        auto const bound = resolved(types, type);
        auto const withParts = [&](std::string_view name) {
            auto text = std::format("{}<", name);
            for (auto const& part: partsOf(types, bound))
                text += nameOf(types, part) + ",";
            return text + ">";
        };
        return std::visit(
            core::Overloaded {
                [](PrimitiveType const& it) { return std::format("{}", std::to_underlying(it.primitive)); },
                [&](ListType const&) { return withParts("list"); },
                [&](OptionType const&) { return withParts("option"); },
                [&](ResultType const&) { return withParts("result"); },
                [&](TupleType const&) { return withParts("tuple"); },
                [&](NamedType const& it) { return withParts(std::format("{}.{}", it.module, it.name)); },
                [&](RefType const&) { return withParts("ref"); },
                [&](LazyType const&) { return withParts("lazy"); },
                [](SeqType const&) { return std::string { "seq" }; },
                [](FunctionType const&) { return std::string { "fun" }; },
                [&](auto const&) -> std::string {
                    throw NotCountedYet { std::format("not supported yet: {} for the runtime",
                                                      describeValues(types[bound.id])) };
                },
            },
            types[bound.id]);
    }

    /// Writes the functions that copy values of one type.
    class Copier
    {
      public:
        /// @param lowering The function under construction.
        /// @param type The type.
        /// @param description Pushes its description. Only needed for a type that has a type variable of the
        /// function
        ///                    inside.
        Copier(Lowering& lowering, Bound type, std::function<void()> description):
            _lowering { lowering },
            _module { lowering.module() },
            _code { lowering.code() },
            _type { resolved(lowering.module().tree().types(), std::move(type)) },
            _pushDescription { std::move(description) }
        {
        }

        /// @return How a counted value of the type looks.
        [[nodiscard]] Representation representation()
        {
            if (!_type.variable)
                return representationFor(_lowering, _type.id);
            auto slot = SlotRepresentation;
            slot.variable = *_type.variable;
            return slot;
        }

        /// Pushes a collected copy, in generic form, of a counted value, which stays as it is.
        /// @param push Pushes the value.
        void collect(std::function<void()> const& push)
        {
            auto const counted = representation();
            if (isOpen())
            {
                callOfDescription(CollectCodeInFront, slotToGeneric(), [&] {
                    push();
                    changeRepresentation(_module, _code, counted, SlotRepresentation);
                });
                return;
            }
            if (auto const& type = _module.tree().types()[_type.id]; isBuffer(type))
            {
                pushEmptyBuffer(std::get<NamedType>(type).name);
                return;
            }
            if (isBytes(counted))
            {
                auto const bytes = _code.temporary(wasm::I32);
                push();
                _code.emit(LocalSet, bytes);
                keep(_lowering, bytes); // The copy takes it over.
                _code.emit(LocalGet, bytes);
                changeRepresentation(_module, _code, counted, GenericRepresentation);
                return;
            }
            if (counted.runtimeType == HostNumber)
            {
                auto const form =
                    opaqueForm(_module, std::get<NamedType>(_module.tree().types()[_type.id]).name);
                pushGlobal(_module.objects().descriptor(form));
                push();
                _code.emit(StructNew, form.layout.type);
                return;
            }
            push();
            if (counted.layout == Layout::Counted)
                _code.emit(Call, function(Direction::Collect));
            else
                changeRepresentation(_module, _code, counted, GenericRepresentation);
        }

        /// Pushes a counted copy of a collected value.
        /// @param push Pushes the value in generic form.
        void count(std::function<void()> const& push)
        {
            auto const counted = representation();
            if (isOpen())
            {
                callOfDescription(CountCodeInFront, genericToSlot(), push);
                changeRepresentation(_module, _code, SlotRepresentation, counted);
                return;
            }
            push();
            if (counted.runtimeType == HostNumber)
            {
                requireHostNumber();
                auto const form =
                    opaqueForm(_module, std::get<NamedType>(_module.tree().types()[_type.id]).name);
                _code.emit(RefCast, refTo(form.layout.type));
                readField(_module, _code, form.layout, 0, form.layout.fields.front());
                return;
            }
            if (counted.layout == Layout::Counted && !isBytes(counted))
            {
                auto seen = std::set<std::string> {};
                if (!canCross(_module.tree(), _type, Direction::Count, seen))
                    throw NotCountedYet { "not supported yet: a function or a cell from the runtime" };
                _code.emit(Call, function(Direction::Count));
            }
            else
            {
                changeRepresentation(_module, _code, GenericRepresentation, counted);
            }
        }

        /// The types of the functions that a description names.
        [[nodiscard]] static wasm::FuncType slotToGeneric()
        {
            return { .params = { wasm::I32, wasm::I64 }, .results = { GenericValue } };
        }

        [[nodiscard]] static wasm::FuncType genericToSlot()
        {
            return { .params = { wasm::I32, GenericValue }, .results = { wasm::I64 } };
        }

        /// Writes the whole copy here, of an object or a list.
        void collectParts(Local value)
        {
            auto const& type = _module.tree().types()[_type.id];
            if (isList())
            {
                collectList(value);
            }
            else if (std::holds_alternative<RefType>(type))
            {
                collectRef(value);
            }
            else if (std::holds_alternative<LazyType>(type))
            {
                collectLazy(value);
            }
            else if (std::holds_alternative<FunctionType>(type))
            {
                pushNoFunction();
            }
            else if (std::holds_alternative<SeqType>(type))
            {
                pushNoFunction();
                _code.emit(StructNew, _module.runtimeType("seq"));
            }
            else
            {
                collectCases(value);
            }
        }

        void countParts(Local value) { isList() ? countList(value) : countCases(value); }

        /// @return Whether the values are objects or lists.
        [[nodiscard]] bool hasParts()
        {
            auto const counted = representation();
            return counted.layout == Layout::Counted && !isBytes(counted);
        }

      private:
        FunctionRef function(Direction direction)
        {
            auto const isCollecting = direction == Direction::Collect;
            auto const key = std::format(
                "{} {}", isCollecting ? "collect" : "count", nameOf(_module.tree().types(), _type));
            auto& known = _module.copiers();
            if (auto const found = known.find(key); found != known.end())
                return found->second;
            auto& builder = _module.builder();
            auto const [from, to] =
                isCollecting ? std::pair { wasm::I32, GenericValue } : std::pair { GenericValue, wasm::I32 };
            auto& code = builder.addFunction(
                builder.internType(wasm::FuncType { .params = { from }, .results = { to } }),
                isCollecting ? "collect" : "count");
            code.at(SourceRange {});
            // Known before its body, as a value can have others of its type inside.
            known.emplace(key, code.ref());
            auto body = Lowering { _module, code, Representation {} };
            auto copier = Copier { body, _type, {} };
            if (isCollecting)
                copier.collectParts(code.parameter(0));
            else
                copier.countParts(code.parameter(0));
            return code.ref();
        }

        void requireHostNumber() const
        {
            if (isBuffer(_module.tree().types()[_type.id]))
                throw NotCountedYet { "not supported yet: a Buffer or Atomic for the runtime" };
        }

        /// Pushes one without elements, as the runtime only shows what it is.
        void pushEmptyBuffer(std::string_view name)
        {
            constexpr auto IsAtomic = int32_t { -1 }; // in place of a count, see buffers.wat
            _code.emit(ArrayNewFixed, _module.runtimeType("slots"), uint32_t { 0 });
            _code.constI32(name == "Atomic" ? IsAtomic : 0);
            _code.constI32(0);
            _code.constI32(0);
            _code.emit(StructNew, _module.runtimeType("growing"));
        }

        void pushGlobal(std::expected<GlobalRef, CompileError> const& global)
        {
            if (!global)
                throw NotCountedYet { global.error().message };
            _code.emit(GlobalGet, *global);
        }

        [[nodiscard]] bool isOpen() const { return hasOpenParts(_module.tree().types(), _type); }

        [[nodiscard]] bool isList() const
        {
            return std::holds_alternative<ListType>(_module.tree().types()[_type.id]);
        }

        /// Calls code that the description of the type names.
        void callOfDescription(uint32_t inFront,
                               wasm::FuncType const& signature,
                               std::function<void()> const& push)
        {
            auto const description = _code.temporary(wasm::I32);
            if (_type.variable)
                pushDescriptionOf(_lowering, *_type.variable);
            else
                _pushDescription();
            _code.emit(LocalTee, description);
            push();
            _code.emit(LocalGet, description);
            _code.constI32(static_cast<int32_t>(inFront));
            _code.emit(I32Sub);
            _module.useHeap();
            _code.emitAccess(I32Load, 0);
            _module.builder().importTable("counted", "functions");
            _code.emitCallOfTable(CallIndirect, _module.builder().internType(signature));
        }

        /// What copies something inside of the value.
        /// @param offsets Where its description is: an offset from that of the type for each step.
        Copier of(Bound type, std::vector<uint32_t> offsets)
        {
            return Copier { _lowering, std::move(type), [this, steps = std::move(offsets)] {
                               _pushDescription();
                               _module.useHeap();
                               for (auto const offset: steps)
                                   _code.emitAccess(I32Load, offset);
                           } };
        }

        Copier ofElement() { return of(partsOf(_module.tree().types(), _type).front(), { 4 }); }

        Copier ofField(Case const& which, std::size_t field)
        {
            return of(which.fields[field],
                      { 8 + (4 * which.form.caseNumber), 4 + (4 * static_cast<uint32_t>(field)) });
        }

        /// How a collected value of the type looks where the type is known.
        Representation collectedRepresentation()
        {
            auto const scope = ModeScope { _module, ValueMode::Island };
            return representationFor(_lowering, _type.id);
        }

        std::vector<Case> cases()
        {
            auto all = std::vector<Case> {};
            for (auto&& [form, types]:
                 std::views::zip(formsOf(_module, _type.id), fieldsOf(_module.tree(), _type)))
                all.push_back({ .form = form, .fields = std::move(types) });
            return all;
        }

        /// Pushes a function value that nobody calls, as it is only shown.
        void pushNoFunction()
        {
            auto& known = _module.copiers();
            auto found = known.find("no function");
            if (found == known.end())
            {
                auto& code = _module.builder().addFunction(_module.runtimeType("code_0"), "shown");
                code.at(SourceRange {});
                code.emit(Unreachable);
                found = known.emplace("no function", code.ref()).first;
            }
            _code.constI32(0);
            _code.emit(RefFunc, found->second);
            _code.emit(StructNew, _module.runtimeType("function"));
        }

        /// What copies the value in a cell or a `lazy`.
        Copier ofContent() { return of(partsOf(_module.tree().types(), _type).front(), {}); }

        void collectRef(Local value)
        {
            auto const type = _module.runtimeType("ref");
            auto const isNew = _code.temporary(wasm::I32);
            auto const copy = _code.temporary(refTo(type));
            _code.emit(LocalGet, value);
            _code.emit(Call,
                       _module.countedFunction(
                           "shown_cell", { .params = { wasm::I32 }, .results = { refTo(type), wasm::I32 } }));
            _code.emit(LocalSet, isNew);
            _code.emit(LocalSet, copy);
            _code.emit(LocalGet, isNew);
            _code.ifThen([&] {
                auto content = ofContent();
                _code.emit(LocalGet, copy);
                content.collect([&] { pushSlotOf(value, content.representation(), 0); });
                _code.emit(StructSet, type, uint32_t { 0 });
            });
            _code.emit(LocalGet, copy);
        }

        /// The slots of a `lazy` are described at `force` in counted.wat.
        void collectLazy(Local value)
        {
            auto const type = _module.runtimeType("lazy");
            auto content = ofContent();
            _code.emit(LocalGet, value);
            accessSlot(_lowering, I32Load, 1);
            _code.ifElse(
                refTo(type),
                [&] {
                    pushNoFunction();
                    _code.emit(RefNull, GenericValue);
                    _code.constI32(0);
                    _code.emit(StructNew, type);
                },
                [&] {
                    _code.emit(RefNull, refOrNullTo(_module.runtimeType("function")));
                    content.collect([&] { pushSlotOf(value, content.representation(), 2); });
                    _code.constI32(0);
                    _code.emit(StructNew, type);
                });
        }

        void pushSlotOf(Local object, Representation const& representation, std::size_t slot)
        {
            if (representation.layout == Layout::Nothing)
                return;
            _code.emit(LocalGet, object);
            loadSlot(_lowering, representation, slot);
        }

        void collectList(Local value)
        {
            auto const list = _code.temporary(wasm::I32);
            auto const cell = _module.runtimeType("cell");
            auto const copy = _code.temporary(refOrNullTo(cell));
            _code.emit(LocalGet, value);
            _code.emit(LocalSet, list);
            _code.emit(RefNull, refOrNullTo(cell));
            _code.emit(LocalSet, copy);
            auto element = ofElement();
            auto const representation = element.representation();
            _code.block({}, [&](Label end) {
                _code.loop({}, [&](Label next) {
                    _code.emit(LocalGet, list);
                    _code.emit(I32Eqz);
                    _code.branchIf(end);
                    element.collect([&] {
                        _code.emit(LocalGet, list);
                        loadSlot(_lowering, representation, HeadSlot);
                    });
                    _code.emit(LocalGet, copy);
                    _code.emit(StructNew, cell);
                    _code.emit(LocalSet, copy);
                    _code.emit(LocalGet, list);
                    accessSlot(_lowering, I32Load, TailSlot);
                    _code.emit(LocalSet, list);
                    _code.branch(next);
                });
            });
            _code.emit(LocalGet, copy);
            _code.emit(Call, _module.runtimeFunction("turned"));
        }

        void countList(Local value)
        {
            auto const list = _code.temporary(refOrNullTo(_module.runtimeType("cell")));
            auto const copy = _code.temporary(wasm::I32);
            _code.emit(LocalGet, value);
            changeRepresentation(_module, _code, GenericRepresentation, collectedRepresentation());
            _code.emit(LocalSet, list);
            _code.constI32(0);
            _code.emit(LocalSet, copy);
            auto element = ofElement();
            auto const parts = std::array { element.representation(), CountedRepresentation };
            _code.block({}, [&](Label end) {
                _code.loop({}, [&](Label next) {
                    _code.emit(LocalGet, list);
                    _code.emit(RefIsNull);
                    _code.branchIf(end);
                    pushObject(_lowering, 0, parts, [&](std::size_t slot) {
                        if (slot == TailSlot)
                            _code.emit(LocalGet, copy);
                        else
                            element.count([&] {
                                _code.emit(LocalGet, list);
                                readCell(_module, _code, CellField::Head);
                            });
                    });
                    _code.emit(LocalSet, copy);
                    _code.emit(LocalGet, list);
                    readCell(_module, _code, CellField::Tail);
                    _code.emit(LocalSet, list);
                    _code.branch(next);
                });
            });
            _code.emit(LocalGet, copy);
            _code.emit(
                Call,
                _module.countedFunction("turned", { .params = { wasm::I32 }, .results = { wasm::I32 } }));
        }

        /// Goes on at @p other unless the value is of a case.
        void leaveUnless(Local value, Case const& which, std::size_t count, Label other)
        {
            auto const number = static_cast<int32_t>(which.form.caseNumber);
            if (which.fields.empty())
            {
                _code.emit(LocalGet, value);
                _code.constI32(number);
                _code.emit(I32Ne);
                _code.branchIf(other);
                return;
            }
            if (count == 1)
                return;
            _code.emit(LocalGet, value);
            _code.constI32(static_cast<int32_t>(FirstAddress));
            _code.emit(I32LtU);
            _code.branchIf(other);
            _module.useHeap();
            _code.emit(LocalGet, value);
            _code.emitAccess(I32Load, 4);
            _code.constI32(24);
            _code.emit(I32ShrU);
            _code.constI32(number);
            _code.emit(I32Ne);
            _code.branchIf(other);
        }

        void collectCases(Local value)
        {
            auto const all = cases();
            _code.block(GenericValue, [&](Label done) {
                for (auto const& each: all)
                    _code.block({}, [&](Label other) {
                        leaveUnless(value, each, all.size(), other);
                        collectCase(value, each);
                        _code.branch(done);
                    });
                _code.emit(Unreachable);
            });
        }

        void collectCase(Local value, Case const& which)
        {
            auto const& layout = which.form.layout;
            auto const head = layout.fields.empty() ? _module.objects().constant(which.form)
                                                    : _module.objects().descriptor(which.form);
            pushGlobal(head);
            if (layout.fields.empty())
                return;
            for (auto const slot: std::views::iota(std::size_t { 0 }, which.fields.size()))
            {
                auto field = ofField(which, slot);
                auto const representation = field.representation();
                auto const push = [&] {
                    _code.emit(LocalGet, value);
                    loadSlot(_lowering, representation, slot);
                };
                if (layout.fields[slot] == representation && representation.runtimeType != HostNumber)
                {
                    push();
                    continue;
                }
                field.collect(push);
                changeRepresentation(_module, _code, GenericRepresentation, layout.fields[slot]);
            }
            _code.emit(StructNew, layout.type);
        }

        void countCases(Local value)
        {
            auto const collected = collectedRepresentation();
            auto const object = _code.temporary(collected.value);
            auto const number = _code.temporary(wasm::I32);
            _code.emit(LocalGet, value);
            changeRepresentation(_module, _code, GenericRepresentation, collected);
            _code.emit(LocalSet, object);
            auto const all = cases();
            if (all.size() > 1)
            {
                _code.emit(LocalGet, object);
                readCaseNumber(_module, _code);
                _code.emit(LocalSet, number);
            }
            _code.block(wasm::I32, [&](Label done) {
                for (auto const& each: all)
                    _code.block({}, [&](Label other) {
                        if (all.size() > 1)
                        {
                            _code.emit(LocalGet, number);
                            _code.constI32(static_cast<int32_t>(each.form.caseNumber));
                            _code.emit(I32Ne);
                            _code.branchIf(other);
                        }
                        countCase(object, each);
                        _code.branch(done);
                    });
                _code.emit(Unreachable);
            });
        }

        void countCase(Local value, Case const& which)
        {
            if (which.fields.empty())
            {
                _code.constI32(static_cast<int32_t>(which.form.caseNumber));
                return;
            }
            auto slots = std::vector<Representation> {};
            for (auto const field: std::views::iota(std::size_t { 0 }, which.fields.size()))
                slots.push_back(ofField(which, field).representation());
            auto const& layout = which.form.layout;
            pushObject(_lowering, which.form.caseNumber, slots, [&](std::size_t slot) {
                ofField(which, slot).count([&] {
                    _code.emit(LocalGet, value);
                    _code.emit(RefCast, refTo(layout.type));
                    readField(_module, _code, layout, static_cast<uint32_t>(slot), GenericRepresentation);
                });
            });
        }

        Lowering& _lowering;
        ModuleContext& _module;
        FunctionBuilder& _code;
        Bound _type;
        std::function<void()> _pushDescription; ///< See the constructor.
    };

    /// What copies the values of a type of the function under construction.
    Copier copierOf(Lowering& lowering, TypeId type)
    {
        return Copier { lowering, { .id = type, .around = nullptr }, [&lowering, type] {
                           pushDescription(lowering, type);
                       } };
    }

    /// Writes one of the functions that a description names.
    /// @param writeCopy Writes the copy. Gets what copies, and the value.
    FunctionRef addCopyFunction(ModuleContext& module,
                                std::string_view name,
                                wasm::FuncType const& signature,
                                Bound const& type,
                                std::size_t parts,
                                Direction direction,
                                std::function<void(Copier&, FunctionBuilder&, Local)> const& writeCopy)
    {
        auto& code = module.builder().addFunction(module.builder().internType(signature), name);
        code.at(SourceRange {});
        auto body = Lowering { module, code, Representation {} };
        auto const description = code.parameter(0);
        auto known = std::vector<Temporary> {};
        for (auto const index: std::views::iota(std::size_t { 0 }, parts))
        {
            known.push_back(code.temporary(wasm::I32));
            code.emit(LocalGet, description);
            code.constI32(static_cast<int32_t>(DescriptionPrefix - (4 * index)));
            code.emit(I32Sub);
            module.useHeap();
            code.emitAccess(I32Load, 0);
            code.emit(LocalSet, known.back());
        }
        body.setDescriptions(known | std::views::transform([](Temporary const& it) { return it.local(); })
                             | std::ranges::to<std::vector>());
        auto seen = std::set<std::string> {};
        if (canCross(module.tree(), type, direction, seen))
        {
            auto copier = Copier { body, type, [&] { code.emit(LocalGet, description); } };
            writeCopy(copier, code, code.parameter(1));
        }
        else
        {
            // Nobody hands such a value to the runtime where its type is known.
            code.emit(Unreachable);
        }
        return code.ref();
    }

    /// How the runtime of today has a slot.
    constexpr auto SlotAsNumber =
        Representation { .layout = Layout::Unboxed, .value = wasm::I64, .runtimeType = "box_i64" };

    /// Pushes the argument of a function with counted values.
    /// @param value Where the runtime has put it.
    /// @return How it looks.
    Representation pushArgument(Lowering& body, TypeId type, Local value, Bridge bridge)
    {
        auto& module = body.module();
        auto& code = body.code();
        auto const representation = representationFor(body, type);
        auto const pushSlot = [&](Representation const& wanted) {
            changeRepresentation(module, code, GenericRepresentation, SlotAsNumber);
            changeRepresentation(module, code, SlotRepresentation, wanted);
        };
        switch (bridge)
        {
            case Bridge::Runtime: {
                auto copier = copierOf(body, type);
                copier.count([&] { code.emit(LocalGet, value); });
                return copier.representation();
            }
            case Bridge::Thread:
                // `Thread.both` gives the `unit` of the runtime, which is no slot.
                if (representation.layout == Layout::Nothing)
                    return representation;
                code.emit(LocalGet, value);
                pushSlot(representation);
                return representation;
            case Bridge::Next: return Representation {}; // `unit`
            case Bridge::LockRead: {
                if (representation.layout == Layout::Nothing)
                    return representation;
                auto const lent = code.temporary(representation.value);
                code.emit(LocalGet, value);
                pushSlot(representation);
                code.emit(LocalSet, lent);
                // The lock can go to another thread while something of it is still used here.
                pushCopy(body, type, representation, lent.local());
                changeRepresentation(module, code, SlotRepresentation, representation);
                return representation;
            }
            case Bridge::LockChange: break;
        }
        auto const content =
            std::array { representationFor(body, std::get<RefType>(module.tree().types()[type]).value) };
        pushObject(body, 0, content, [&](std::size_t) {
            auto const cell = module.runtimeType("ref");
            code.emit(LocalGet, value);
            code.emit(RefCast, refTo(cell));
            code.emit(StructGet, cell, uint32_t { 0 });
            pushSlot(content.front());
        });
        return representation;
    }

    /// Gives the object in a slot another user.
    void keepSlot(Lowering& body, Local slot)
    {
        auto const object = body.code().temporary(wasm::I32);
        body.code().emit(LocalGet, slot);
        changeRepresentation(body.module(), body.code(), SlotRepresentation, CountedRepresentation);
        body.code().emit(LocalSet, object);
        keep(body, object);
    }

    /// Puts a copy of what a function has left in its cell into that of the runtime, and ends the cell.
    /// @param type The type of the cell.
    /// @param target The cell of the runtime.
    /// @param slot The one of the function.
    void giveBack(Lowering& body, TypeId type, Local target, Local slot)
    {
        auto& module = body.module();
        auto& code = body.code();
        auto const inside = std::get<RefType>(module.tree().types()[type]).value;
        auto const representation = representationFor(body, inside);
        auto const cell = code.temporary(wasm::I32);
        code.emit(LocalGet, slot);
        changeRepresentation(module, code, SlotRepresentation, CountedRepresentation);
        code.emit(LocalSet, cell);
        auto content = std::optional<Temporary> {};
        if (representation.layout != Layout::Nothing)
        {
            content.emplace(code.temporary(representation.value));
            code.emit(LocalGet, cell);
            loadSlot(body, representation, 0);
            code.emit(LocalSet, *content);
        }
        code.emit(LocalGet, target);
        code.emit(RefCast, refTo(module.runtimeType("ref")));
        pushCopy(body, inside, representation, content ? std::optional { content->local() } : std::nullopt);
        changeRepresentation(module, code, SlotAsNumber, GenericRepresentation);
        code.emit(StructSet, module.runtimeType("ref"), uint32_t { 0 });
        release(body, cell);
    }

    /// Pushes an option of today: `Some` with a slot, or something else if there is no value.
    void pushNext(Lowering& body, TypeId type, Local option)
    {
        auto& module = body.module();
        auto& code = body.code();
        auto const inside = std::get<OptionType>(module.tree().types()[type]).value;
        auto const representation = representationFor(body, inside);
        auto const some = [&] {
            auto const scope = ModeScope { module, ValueMode::Island };
            return formsOf(module, type).front();
        }();
        auto const descriptor = module.objects().descriptor(some);
        if (!descriptor)
            throw NotCountedYet { descriptor.error().message };
        code.emit(LocalGet, option);
        code.constI32(static_cast<int32_t>(FirstAddress));
        code.emit(I32LtU);
        code.ifElse(
            GenericValue,
            [&] { changeRepresentation(module, code, Representation {}, GenericRepresentation); },
            [&] {
                auto value = std::optional<Temporary> {};
                if (representation.layout != Layout::Nothing)
                {
                    value.emplace(code.temporary(representation.value));
                    code.emit(LocalGet, option);
                    loadSlot(body, representation, 0);
                    code.emit(LocalSet, *value);
                }
                code.emit(GlobalGet, *descriptor);
                pushCopy(
                    body, inside, representation, value ? std::optional { value->local() } : std::nullopt);
                changeRepresentation(module, code, SlotAsNumber, GenericRepresentation);
                code.emit(StructNew, some.layout.type);
            });
    }

    /// Replaces the slot on the stack, which a function has given, with what the runtime gets.
    void convertResult(Lowering& body, TypeId type, Bridge bridge)
    {
        auto& module = body.module();
        auto& code = body.code();
        if (bridge == Bridge::LockRead || bridge == Bridge::LockChange)
        {
            changeRepresentation(module, code, SlotAsNumber, GenericRepresentation);
            return;
        }
        auto const counted = representationFor(body, type);
        changeRepresentation(module, code, SlotRepresentation, counted);
        auto result = std::optional<Temporary> {};
        if (counted.layout != Layout::Nothing)
        {
            result.emplace(code.temporary(counted.value));
            code.emit(LocalSet, *result);
        }
        if (bridge == Bridge::Thread)
        {
            pushCopy(body, type, counted, result ? std::optional { result->local() } : std::nullopt);
            changeRepresentation(module, code, SlotAsNumber, GenericRepresentation);
        }
        else if (bridge == Bridge::Next)
        {
            pushNext(body, type, *result);
        }
        else if (!result)
        {
            changeRepresentation(module, code, counted, GenericRepresentation);
        }
        else
        {
            copierOf(body, type).collect([&] { code.emit(LocalGet, *result); });
        }
        if (result)
            release(body, counted, *result);
    }

    /// Writes the code of a function value of today that calls one with counted values.
    /// @param wrapper Its type: a function value with the other one and the descriptions behind the usual
    /// fields.
    /// @param descriptions How many descriptions there are.
    FunctionRef addWrapperCode(
        ModuleContext& module, TypeId type, TypeRef wrapper, std::size_t descriptions, Bridge bridge)
    {
        auto const& types = module.tree().types();
        auto const arity = arityOf(types, type);
        auto& code =
            module.builder().addFunction(module.runtimeType(nameForArguments("code_", arity)), "wrapper");
        code.at(SourceRange {});
        auto body = Lowering { module, code, GenericRepresentation };
        auto const pushField = [&](uint32_t field) {
            code.emit(LocalGet, code.parameter(0));
            code.emit(RefCast, refTo(wrapper));
            code.emit(StructGet, wrapper, field);
        };
        auto known = std::vector<Local> {};
        for (auto const index: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(descriptions)))
        {
            known.push_back(code.local(wasm::I32));
            pushField(WrappedField + 1 + index);
            code.emit(LocalSet, known.back());
        }
        body.setDescriptions(std::move(known));

        auto const function = code.temporary(wasm::I32);
        pushField(WrappedField);
        code.emit(LocalSet, function);
        // The call takes over one user.
        keep(body, function);
        auto slots = std::vector<Temporary> {};
        auto given = std::vector<SlotArgument> {};
        auto rest = type;
        for (auto const index: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(arity)))
        {
            auto const& curried = std::get<FunctionType>(types[rest]);
            auto const argument = pushArgument(body, curried.parameter, code.parameter(index + 1), bridge);
            changeRepresentation(module, code, argument, SlotRepresentation);
            slots.push_back(code.temporary(wasm::I64));
            code.emit(LocalSet, slots.back());
            given.emplace_back(argument, slots.back().local());
            rest = curried.result;
        }
        // The cell belongs to the call, and what is in it then goes back to the lock.
        if (bridge == Bridge::LockChange)
            keepSlot(body, slots.front());
        callFunctionValue(body, function, given, CallPosition::Inner);

        if (bridge == Bridge::LockChange)
            giveBack(body, std::get<FunctionType>(types[type]).parameter, code.parameter(1), slots.front());
        convertResult(body, rest, bridge);
        return code.ref();
    }

    /// Replaces the function value on the stack with one of today that calls it, for the call under
    /// construction.
    void wrapFunction(Lowering& lowering, TypeId type)
    {
        auto& module = lowering.module();
        auto& code = lowering.code();
        auto* const functions = lowering.functionsForRuntime();
        auto const arity = arityOf(module.tree().types(), type);
        if (functions == nullptr || arity > MostSeparateArguments)
            throw NotCountedYet { "not supported yet: values of type fun for the runtime" };
        auto& function = functions->given.emplace_back(code.temporary(wasm::I32));
        code.emit(LocalSet, function);
        pushBridge(lowering, type, function, Bridge::Runtime);
    }

    /// Writes what becomes of the function values that a call has handed to the runtime, behind that call.
    void endFunctions(Lowering& lowering, FunctionsForRuntime const& functions)
    {
        auto& code = lowering.code();
        for (auto const& function: functions.given)
        {
            if (functions.use != FunctionUse::Forever)
            {
                release(lowering, function);
                continue;
            }
            code.emit(LocalGet, function);
            code.emit(
                Call,
                lowering.module().countedFunction("handed_over", { .params = { wasm::I32 }, .results = {} }));
        }
    }

    /// Replaces the counted value on the stack with a collected copy.
    void toCollected(Lowering& lowering, TypeId type)
    {
        auto const* const functions = lowering.functionsForRuntime();
        auto const isShown = functions != nullptr && functions->use == FunctionUse::Shown;
        if (!isShown && std::holds_alternative<FunctionType>(lowering.module().tree().types()[type]))
        {
            wrapFunction(lowering, type);
            return;
        }
        auto& code = lowering.code();
        auto& module = lowering.module();
        auto const counted = representationFor(lowering, type);
        if (counted.layout != Layout::Counted && counted.layout != Layout::Slot
            && counted.runtimeType != HostNumber)
            return;
        auto const collected = [&] {
            auto const scope = ModeScope { module, ValueMode::Island };
            return representationFor(lowering, type);
        }();
        if (isBytes(counted))
        {
            changeRepresentation(module, code, counted, collected);
            return;
        }
        auto seen = std::set<std::string> {};
        if (!isShown && !canCross(module.tree(), { .id = type, .around = nullptr }, Direction::Count, seen))
            throw NotCountedYet { std::format("not supported yet: {} for the runtime",
                                              describeValues(module.tree().types()[type])) };
        if (isShown)
            code.emit(Call, module.countedFunction("forget_cells", {}));
        auto const value = code.temporary(counted.value);
        code.emit(LocalSet, value);
        copierOf(lowering, type).collect([&] { code.emit(LocalGet, value); });
        release(lowering, counted, value);
        changeRepresentation(module, code, GenericRepresentation, collected);
    }
} // namespace

void pushBridge(Lowering& lowering, TypeId type, Local function, Bridge bridge)
{
    auto& module = lowering.module();
    auto& code = lowering.code();
    auto const descriptions = lowering.descriptions();
    auto const field = [](wasm::ValueType const& value) {
        return wasm::FieldType { .storage = { .value = value }, .mutability = wasm::Mutability::Const };
    };
    // The first two are those of `$function`.
    auto structure = wasm::StructType { .fields = { field(wasm::I32), field(wasm::NonNullFuncRef) } };
    structure.fields.insert(structure.fields.end(), 1 + descriptions.size(), field(wasm::I32));
    auto const wrapper = module.builder().internType(wasm::SubType {
        .finality = wasm::Finality::Final,
        .supertype = std::to_underlying(module.runtimeType("function")),
        .composite = std::move(structure),
    });
    auto const written = addWrapperCode(module, type, wrapper, descriptions.size(), bridge);
    code.constI32(static_cast<int32_t>(arityOf(module.tree().types(), type)));
    code.emit(RefFunc, written);
    code.emit(LocalGet, function);
    for (auto const description: descriptions)
        code.emit(LocalGet, description);
    code.emit(StructNew, wrapper);
}

void pushCopy(Lowering& lowering,
              TypeId type,
              Representation const& representation,
              std::optional<Local> value)
{
    auto& code = lowering.code();
    auto& module = lowering.module();
    auto const pushSlot = [&] {
        if (value)
            code.emit(LocalGet, *value);
        changeRepresentation(module, code, representation, SlotRepresentation);
    };
    if (!canHaveUsers(representation))
    {
        pushSlot();
        return;
    }
    pushDescription(lowering, type);
    pushSlot();
    auto const copied =
        module.countedFunction("copied", { .params = { wasm::I32, wasm::I64 }, .results = { wasm::I64 } });
    lowering.countdown().call([&] { code.emit(Call, copied); });
}

bool canHoldCell(ModuleContext const& module, TypeId type)
{
    auto seen = std::set<std::string> {};
    return canHoldCell(module.tree(), { .id = type, .around = nullptr }, seen);
}

void requireClosed(Lowering& lowering, TypeId type)
{
    if (hasTypeVariable(lowering.module().tree().types(), type))
        throw NotCountedYet { "not supported yet: threads in generic code" };
}

void replaceWithCollected(Lowering& lowering, TypeId type)
{
    toCollected(lowering, type);
}

void replaceWithCounted(Lowering& lowering, TypeId type)
{
    auto& module = lowering.module();
    auto& code = lowering.code();
    auto const collected = [&] {
        auto const scope = ModeScope { module, ValueMode::Island };
        return representationFor(lowering, type);
    }();
    auto const value = code.temporary(GenericValue);
    changeRepresentation(module, code, collected, GenericRepresentation);
    code.emit(LocalSet, value);
    copierOf(lowering, type).count([&] { code.emit(LocalGet, value); });
}

CopyFunctions copyFunctionsOf(ModuleContext& module, TypeId example, std::size_t parts)
{
    // Its parts are type variables of the functions, whatever they are in the example.
    auto open = std::vector<Bound> {};
    for (auto const index: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(parts)))
        open.push_back({ .id = example, .around = nullptr, .variable = index });
    auto const type =
        Bound { .id = example,
                .around = nullptr,
                .variable = std::nullopt,
                .parts = parts > 0 ? std::make_shared<std::vector<Bound> const>(std::move(open)) : nullptr };
    return {
        .collect = addCopyFunction(module,
                                   "collect_any",
                                   Copier::slotToGeneric(),
                                   type,
                                   parts,
                                   Direction::Collect,
                                   [&](Copier& copier, FunctionBuilder& code, Local value) {
                                       auto const counted = copier.representation();
                                       auto const known = code.temporary(
                                           counted.layout == Layout::Nothing ? wasm::I64 : counted.value);
                                       code.emit(LocalGet, value);
                                       if (counted.layout != Layout::Nothing)
                                           changeRepresentation(module, code, SlotRepresentation, counted);
                                       code.emit(LocalSet, known);
                                       if (copier.hasParts())
                                       {
                                           copier.collectParts(known);
                                           return;
                                       }
                                       copier.collect([&] {
                                           if (counted.layout != Layout::Nothing)
                                               code.emit(LocalGet, known);
                                       });
                                   }),
        .count = addCopyFunction(module,
                                 "count_any",
                                 Copier::genericToSlot(),
                                 type,
                                 parts,
                                 Direction::Count,
                                 [&](Copier& copier, FunctionBuilder& code, Local value) {
                                     if (copier.hasParts())
                                         copier.countParts(value);
                                     else
                                         copier.count([&] { code.emit(LocalGet, value); });
                                     changeRepresentation(
                                         module, code, copier.representation(), SlotRepresentation);
                                 }),
    };
}

Lowered lowerAsIsland(Lowering& lowering, Expr const& expr, LowerFunction rule)
{
    auto& module = lowering.module();
    auto collected = Representation {};
    {
        auto const scope = ModeScope { module, ValueMode::Island };
        collected = representationFor(lowering, expr.type);
        auto const use = functionUseOf(expr);
        auto functions = FunctionsForRuntime { .use = use.value_or(FunctionUse::DuringCall), .given = {} };
        auto* const outer = lowering.setFunctionsForRuntime(use ? &functions : nullptr);
        auto lowered = rule(lowering, expr);
        lowering.setFunctionsForRuntime(outer);
        if (!lowered)
            return lowered;
        endFunctions(lowering, functions);
    }
    auto const counted = representationFor(lowering, expr.type);
    if ((!canHaveUsers(counted) && counted.runtimeType != HostNumber) || isBytes(counted))
    {
        changeRepresentation(module, lowering.code(), collected, counted);
        return {};
    }
    auto& code = lowering.code();
    auto const value = code.temporary(GenericValue);
    changeRepresentation(module, code, collected, GenericRepresentation);
    code.emit(LocalSet, value);
    copierOf(lowering, expr.type).count([&] { code.emit(LocalGet, value); });
    return {};
}

Lowered lowerForIsland(Lowering& lowering, ExprId id)
{
    auto const scope = ModeScope { lowering.module(), ValueMode::Counted };
    return lowering.lower(id).transform([&] {
        // The work of the node only begins behind all of its operands.
        auto const added = lowering.code().adding();
        lowering.letGo(id);
        toCollected(lowering, lowering.expr(id).type);
    });
}

} // namespace endo::codegen
