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

namespace endo::codegen
{

using namespace typedtree;
using enum wasm::Opcode;

namespace
{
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
        std::shared_ptr<std::vector<Bound> const>
            around; ///< One type for each variable; null if there are none.
    };

    /// A form of a type, with the types of its fields.
    struct Case
    {
        ObjectForm form;           ///< The form, as collected values have it.
        std::vector<Bound> fields; ///< The types.
    };

    /// @return The type that @p bound stands for, which is no variable.
    Bound resolved(TypeTable const& types, Bound bound)
    {
        while (auto const* const variable = std::get_if<TypeVariable>(&types[bound.id]))
        {
            if (bound.around == nullptr || variable->index >= bound.around->size())
                throw NotCountedYet { "not supported yet: a value of any type for the runtime" };
            auto next = (*bound.around)[variable->index];
            bound = std::move(next);
        }
        return bound;
    }

    /// @return A name that only equal types have.
    std::string nameOf(TypeTable const& types, Bound const& type)
    {
        auto const bound = resolved(types, type);
        auto const ofParts = [&](std::string_view name, std::span<TypeId const> parts) {
            auto text = std::format("{}<", name);
            for (auto const part: parts)
                text += nameOf(types, { .id = part, .around = bound.around }) + ",";
            return text + ">";
        };
        return std::visit(
            core::Overloaded {
                [](PrimitiveType const& it) { return std::format("{}", std::to_underlying(it.primitive)); },
                [&](ListType const& it) { return ofParts("list", std::array { it.element }); },
                [&](OptionType const& it) { return ofParts("option", std::array { it.value }); },
                [&](ResultType const& it) { return ofParts("result", std::array { it.ok, it.error }); },
                [&](TupleType const& it) { return ofParts("tuple", it.elements); },
                [&](NamedType const& it) {
                    return ofParts(std::format("{}.{}", it.module, it.name), it.arguments);
                },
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
        Copier(Lowering& lowering, Bound type):
            _lowering { lowering },
            _module { lowering.module() },
            _code { lowering.code() },
            _type { resolved(lowering.module().tree().types(), std::move(type)) }
        {
        }

        /// Replaces a counted value, which stays as it is, with a collected copy in generic form.
        void collect(std::function<void()> const& push)
        {
            auto const representation = representationFor(_lowering, _type.id);
            if (representation.runtimeType == CountedText)
            {
                auto const text = _code.temporary(wasm::I32);
                push();
                _code.emit(LocalSet, text);
                keep(_lowering, text); // to_string() takes it over.
                _code.emit(LocalGet, text);
                changeRepresentation(_module, _code, representation, GenericRepresentation);
                return;
            }
            push();
            if (representation.layout == Layout::Counted)
                _code.emit(Call, function(Direction::Collect));
            else
                changeRepresentation(_module, _code, representation, GenericRepresentation);
        }

        /// Pushes a counted copy of a collected value in generic form.
        void count(std::function<void()> const& push)
        {
            auto const representation = representationFor(_lowering, _type.id);
            push();
            if (representation.layout == Layout::Counted && representation.runtimeType != CountedText)
                _code.emit(Call, function(Direction::Count));
            else
                changeRepresentation(_module, _code, GenericRepresentation, representation);
        }

      private:
        enum class Direction : uint8_t
        {
            Collect,
            Count,
        };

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
            auto copier = Copier { body, _type };
            auto const isList = std::holds_alternative<ListType>(_module.tree().types()[_type.id]);
            if (isCollecting)
                isList ? copier.collectList() : copier.collectCases();
            else
                isList ? copier.countList() : copier.countCases();
            return code.ref();
        }

        Copier of(Bound type) { return Copier { _lowering, std::move(type) }; }

        Copier ofElement()
        {
            auto const& list = std::get<ListType>(_module.tree().types()[_type.id]);
            return of({ .id = list.element, .around = _type.around });
        }

        /// How a collected value of the type looks where the type is known.
        Representation collectedRepresentation()
        {
            auto const scope = ModeScope { _module, ValueMode::Island };
            return representationFor(_lowering, _type.id);
        }

        std::vector<Case> cases()
        {
            auto const& tree = _module.tree();
            auto fields = std::vector<std::vector<Bound>> {};
            auto const add = [&](std::span<TypeId const> types) {
                fields.push_back(types | std::views::transform([&](TypeId id) {
                                     return Bound { .id = id, .around = _type.around };
                                 })
                                 | std::ranges::to<std::vector>());
            };
            std::visit(core::Overloaded {
                           [&](OptionType const& it) {
                               add(std::array { it.value });
                               add({});
                           },
                           [&](ResultType const& it) {
                               add(std::array { it.ok });
                               add(std::array { it.error });
                           },
                           [&](TupleType const& it) { add(it.elements); },
                           [&](NamedType const& it) {
                               auto arguments = std::vector<Bound> {};
                               for (auto const argument: it.arguments)
                                   arguments.push_back({ .id = argument, .around = _type.around });
                               auto const inside =
                                   std::make_shared<std::vector<Bound> const>(std::move(arguments));
                               auto const addFields = [&](std::vector<Field> const& declared) {
                                   auto& types = fields.emplace_back();
                                   for (auto const& field: declared)
                                       types.push_back({ .id = field.type, .around = inside });
                               };
                               auto const& definition = tree.findTypeDecl(it.module, it.name)->definition;
                               if (auto const* const record = std::get_if<RecordDecl>(&definition))
                                   addFields(record->fields);
                               else
                                   for (auto const& each: std::get<UnionDecl>(definition).cases)
                                       addFields(each.fields);
                           },
                           [](auto const&) { throw BuilderMisuse { "a type was taken for one of objects" }; },
                       },
                       tree.types()[_type.id]);
            auto all = std::vector<Case> {};
            for (auto&& [form, types]: std::views::zip(formsOf(_module, _type.id), fields))
                all.push_back({ .form = form, .fields = std::move(types) });
            return all;
        }

        void collectList()
        {
            auto const list = _code.temporary(wasm::I32);
            auto const cell = _module.runtimeType("cell");
            auto const copy = _code.temporary(refOrNullTo(cell));
            _code.emit(LocalGet, _code.parameter(0));
            _code.emit(LocalSet, list);
            _code.emit(RefNull, refOrNullTo(cell));
            _code.emit(LocalSet, copy);
            auto element = ofElement();
            auto const representation = representationFor(_lowering, element._type.id);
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

        void countList()
        {
            auto const list = _code.temporary(refOrNullTo(_module.runtimeType("cell")));
            auto const copy = _code.temporary(wasm::I32);
            _code.emit(LocalGet, _code.parameter(0));
            changeRepresentation(_module, _code, GenericRepresentation, collectedRepresentation());
            _code.emit(LocalSet, list);
            _code.constI32(0);
            _code.emit(LocalSet, copy);
            auto element = ofElement();
            auto const parts =
                std::array { representationFor(_lowering, element._type.id), CountedRepresentation };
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

        void collectCases()
        {
            auto const value = _code.parameter(0);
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
            if (!head)
                throw NotCountedYet { head.error().message };
            _code.emit(GlobalGet, *head);
            if (layout.fields.empty())
                return;
            for (auto const slot: std::views::iota(std::size_t { 0 }, which.fields.size()))
            {
                auto field = of(which.fields[slot]);
                auto const representation = representationFor(_lowering, field._type.id);
                auto const push = [&] {
                    _code.emit(LocalGet, value);
                    loadSlot(_lowering, representation, slot);
                };
                if (layout.fields[slot] == representation)
                {
                    push();
                    continue;
                }
                field.collect(push);
                changeRepresentation(_module, _code, GenericRepresentation, layout.fields[slot]);
            }
            _code.emit(StructNew, layout.type);
        }

        void countCases()
        {
            auto const collected = collectedRepresentation();
            auto const value = _code.temporary(collected.value);
            auto const number = _code.temporary(wasm::I32);
            _code.emit(LocalGet, _code.parameter(0));
            changeRepresentation(_module, _code, GenericRepresentation, collected);
            _code.emit(LocalSet, value);
            auto const all = cases();
            if (all.size() > 1)
            {
                _code.emit(LocalGet, value);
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
                        countCase(value, each);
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
            for (auto const& field: which.fields)
                slots.push_back(representationFor(_lowering, of(field)._type.id));
            auto const& layout = which.form.layout;
            pushObject(_lowering, which.form.caseNumber, slots, [&](std::size_t slot) {
                of(which.fields[slot]).count([&] {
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
    };

    /// Replaces the counted value on the stack with a collected copy.
    void toCollected(Lowering& lowering, TypeId type)
    {
        auto& code = lowering.code();
        auto& module = lowering.module();
        auto const counted = representationFor(lowering, type);
        if (counted.layout == Layout::Nothing || counted.layout == Layout::Unboxed
            || counted.layout == Layout::Object)
            return;
        auto const collected = [&] {
            auto const scope = ModeScope { module, ValueMode::Island };
            return representationFor(lowering, type);
        }();
        if (counted.runtimeType == CountedText)
        {
            changeRepresentation(module, code, counted, collected);
            return;
        }
        auto const value = code.temporary(counted.value);
        code.emit(LocalSet, value);
        Copier { lowering, { .id = type, .around = nullptr } }.collect([&] { code.emit(LocalGet, value); });
        release(lowering, counted, value);
        changeRepresentation(module, code, GenericRepresentation, collected);
    }
} // namespace

Lowered lowerAsIsland(Lowering& lowering, Expr const& expr, LowerFunction rule)
{
    auto& module = lowering.module();
    auto collected = Representation {};
    {
        auto const scope = ModeScope { module, ValueMode::Island };
        collected = representationFor(lowering, expr.type);
        if (auto lowered = rule(lowering, expr); !lowered)
            return lowered;
    }
    auto const counted = representationFor(lowering, expr.type);
    if (counted.layout != Layout::Counted || counted.runtimeType == CountedText)
    {
        changeRepresentation(module, lowering.code(), collected, counted);
        return {};
    }
    auto& code = lowering.code();
    auto const value = code.temporary(GenericValue);
    changeRepresentation(module, code, collected, GenericRepresentation);
    code.emit(LocalSet, value);
    Copier { lowering, { .id = expr.type, .around = nullptr } }.count([&] { code.emit(LocalGet, value); });
    return {};
}

Lowered lowerForIsland(Lowering& lowering, ExprId id)
{
    auto const scope = ModeScope { lowering.module(), ValueMode::Counted };
    return lowering.lower(id).transform([&] {
        lowering.letGo(id);
        toCollected(lowering, lowering.expr(id).type);
    });
}

} // namespace endo::codegen
