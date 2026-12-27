// SPDX-License-Identifier: Apache-2.0
#include <core/Overloaded.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <ranges>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <codegen/Counted.hpp>
#include <codegen/CountedValues.hpp>
#include <codegen/Crossing.hpp>
#include <codegen/Objects.hpp>
#include <codegen/Representation.hpp>
#include <codegen/TypeDescriptions.hpp>
#include <typedtree/Tree.hpp>

namespace endo::codegen
{

using namespace typedtree;
using enum wasm::Opcode;

namespace
{
    /// The kinds in counted.wat.
    enum class Kind : uint8_t
    {
        Unit,
        Signed,
        Unsigned,
        F32,
        F64,
        Text,
        List,
        WithCases,
        Function, ///< Also of a `ref`, a `lazy` and a `seq`, which cannot be compared either.
        Bigint,
        Numbers, ///< An object without values, such as a buffer.
    };

    /// `find` and `remember` in counted.wat take so many parts.
    constexpr auto PartsAtOnce = std::size_t { 16 };

    /// What describes a field: a part of the type, or a type of the declaration.
    using FieldType = std::variant<std::size_t, TypeId>;

    /// What a function that makes descriptions writes.
    struct Form
    {
        std::string name;                          ///< Tells it from others.
        TypeId example {};                         ///< One of its types.
        Kind kind {};                              ///< The kind.
        std::vector<TypeId> parts;                 ///< The parts of the type, such as its type arguments.
        std::vector<std::vector<FieldType>> cases; ///< The fields of each case.
    };

    [[noreturn]] void refuse(Type const& type)
    {
        throw NotCountedYet { std::format("not supported yet: generic code for {}", describeValues(type)) };
    }

    Kind kindOf(Representation const& representation)
    {
        if (representation.layout == Layout::Nothing)
            return Kind::Unit;
        if (representation.runtimeType == CountedText)
            return Kind::Text;
        if (representation.runtimeType == CountedBigint)
            return Kind::Bigint;
        if (representation.value.kind == wasm::ValueKind::F32)
            return Kind::F32;
        if (representation.value.kind == wasm::ValueKind::F64)
            return Kind::F64;
        return representation.runtimeType.starts_with("box_i") ? Kind::Signed : Kind::Unsigned;
    }

    std::vector<FieldType> typesOf(std::vector<Field> const& fields)
    {
        return fields | std::views::transform([](Field const& field) { return FieldType { field.type }; })
               | std::ranges::to<std::vector>();
    }

    Form formOf(ModuleContext& module, TypeId id)
    {
        auto const& tree = module.tree();
        auto const& type = tree.types()[id];
        return std::visit(
            core::Overloaded {
                [&](PrimitiveType const& it) {
                    auto const representation = representationOf(module, id);
                    if (!representation)
                        refuse(type);
                    auto const kind = kindOf(*representation);
                    // Copies tell also those apart that count and compare in the same way.
                    return Form { .name = std::format("primitive {}", std::to_underlying(it.primitive)),
                                  .kind = kind,
                                  .parts = {},
                                  .cases = {} };
                },
                [](FunctionType const&) {
                    return Form { .name = "function", .kind = Kind::Function, .parts = {}, .cases = {} };
                },
                [](RefType const& it) {
                    return Form { .name = "ref", .kind = Kind::Function, .parts = { it.value }, .cases = {} };
                },
                [](LazyType const& it) {
                    return Form {
                        .name = "lazy", .kind = Kind::Function, .parts = { it.value }, .cases = {}
                    };
                },
                [](SeqType const&) {
                    return Form { .name = "seq", .kind = Kind::Function, .parts = {}, .cases = {} };
                },
                [](ListType const& list) {
                    return Form {
                        .name = "list", .kind = Kind::List, .parts = { list.element }, .cases = {}
                    };
                },
                [](OptionType const& option) {
                    return Form { .name = "option",
                                  .kind = Kind::WithCases,
                                  .parts = { option.value },
                                  .cases = { { std::size_t { 0 } }, {} } };
                },
                [](ResultType const& result) {
                    return Form { .name = "result",
                                  .kind = Kind::WithCases,
                                  .parts = { result.ok, result.error },
                                  .cases = { { std::size_t { 0 } }, { std::size_t { 1 } } } };
                },
                [](TupleType const& tuple) {
                    auto fields = std::vector<FieldType> {};
                    for (auto const index: std::views::iota(std::size_t { 0 }, tuple.elements.size()))
                        fields.emplace_back(index);
                    return Form { .name = std::format("tuple {}", tuple.elements.size()),
                                  .kind = Kind::WithCases,
                                  .parts = tuple.elements,
                                  .cases = { std::move(fields) } };
                },
                [&](NamedType const& named) {
                    // It cannot be compared either.
                    if (named.module == BuiltinModule && named.name == "Buffer")
                        return Form { .name = "numbers", .kind = Kind::Numbers, .parts = {}, .cases = {} };
                    if (auto const known = representationOf(module, id);
                        known && known->runtimeType == HostNumber)
                        return Form { .name = named.name, .kind = Kind::Signed, .parts = {}, .cases = {} };
                    auto form = Form { .name = std::format("type {}.{}", named.module, named.name),
                                       .kind = Kind::WithCases,
                                       .parts = named.arguments,
                                       .cases = {} };
                    auto const& definition = tree.findTypeDecl(named.module, named.name)->definition;
                    if (auto const* const record = std::get_if<RecordDecl>(&definition))
                        form.cases.push_back(typesOf(record->fields));
                    else if (auto const* const declared = std::get_if<UnionDecl>(&definition))
                        for (auto const& each: declared->cases)
                            form.cases.push_back(typesOf(each.fields));
                    else
                        refuse(type);
                    return form;
                },
                [&](auto const&) -> Form { refuse(type); },
            },
            type);
    }

    /// How a primitive type is in a buffer.
    struct PrimitiveElements
    {
        Primitive primitive; ///< The type.
        int32_t elements;    ///< The number, see slot 2 in countedBuffers.wat.
    };

    /// Those that are not here take 8 bytes and have users to count.
    constexpr auto PrimitiveElementsRows = std::to_array<PrimitiveElements>({
        { .primitive = Primitive::I8, .elements = 0b0100 },
        { .primitive = Primitive::I16, .elements = 0b0101 },
        { .primitive = Primitive::I32, .elements = 0b0110 },
        { .primitive = Primitive::I64, .elements = 0b0111 },
        { .primitive = Primitive::U8, .elements = 0b0000 },
        { .primitive = Primitive::U16, .elements = 0b0001 },
        { .primitive = Primitive::U32, .elements = 0b0010 },
        { .primitive = Primitive::U64, .elements = 0b0011 },
        { .primitive = Primitive::F32, .elements = 0b0010 },
        { .primitive = Primitive::F64, .elements = 0b0011 },
        { .primitive = Primitive::Bool, .elements = 0b0000 },
        { .primitive = Primitive::Unit, .elements = 0b0000 },
    });

    /// @param type A type that is no variable.
    /// @return How its values are in a buffer.
    int32_t elementsOf(ModuleContext& module, TypeId type)
    {
        constexpr auto Number = int32_t { 0b0011 };
        constexpr auto WithUsers = int32_t { 0b1011 };
        if (auto const* const primitive = std::get_if<PrimitiveType>(&module.tree().types()[type]))
        {
            auto const rows = std::span { PrimitiveElementsRows };
            auto const row = std::ranges::find(rows, primitive->primitive, &PrimitiveElements::primitive);
            return row != rows.end() ? row->elements : WithUsers;
        }
        auto const known = representationOf(module, type);
        return known && known->runtimeType == HostNumber ? Number : WithUsers;
    }

    /// The same with the type that it was made of.
    Form formWithExample(ModuleContext& module, TypeId id)
    {
        auto form = formOf(module, id);
        form.example = id;
        return form;
    }

    FunctionRef helper(ModuleContext& module, std::string_view name, std::size_t parameters)
    {
        return module.countedFunction(
            name, { .params = std::vector(parameters, wasm::I32), .results = { wasm::I32 } });
    }

    bool hasVariables(TypeTable const& types, TypeId id);

    FunctionRef makerFor(ModuleContext& module, Form const& form);

    /// Writes the function that makes the descriptions of a form.
    class MakerBody
    {
      public:
        MakerBody(ModuleContext& module, FunctionBuilder& code, Form const& form):
            _module { module }, _code { code }, _form { form }, _lowering { module, code, Representation {} }
        {
            auto parts = std::vector<Local> {};
            for (auto const index: std::views::iota(std::size_t { 0 }, form.parts.size()))
                parts.push_back(code.parameter(static_cast<uint32_t>(index)));
            _lowering.setDescriptions(std::move(parts));
        }

        void write()
        {
            _module.useHeap();
            joinParts();
            auto const noted = addList();
            auto const type = _code.temporary(wasm::I32);
            _code.emit(GlobalGet, noted);
            pushParts();
            _code.emit(Call, helper(_module, "find", 1 + PartsAtOnce));
            _code.emit(LocalTee, type);
            _code.emit(I32Eqz);
            _code.ifThen([&] {
                // What is in front of it, see counted.wat.
                auto const start = _code.temporary(wasm::I32);
                auto const count = _form.parts.size();
                // An even number of them, so that the description stands at a multiple of 8.
                auto const further = count > PartsInPrefix ? 4 * ((count - PartsInPrefix + 1) / 2 * 2) : 0;
                allocate(further + DescriptionPrefix + 8 + (4 * _form.cases.size()), start);
                if (further > 0)
                {
                    _code.emit(LocalGet, start);
                    _code.constI32(static_cast<int32_t>(further));
                    _code.emit(I32Add);
                    _code.emit(LocalSet, start);
                }
                auto const copies = copyFunctionsOf(_module, _form.example, _form.parts.size());
                store(start, DescriptionPrefix - CollectCodeInFront, [&] {
                    pushNumberOf(_lowering, copies.collect);
                });
                store(start, DescriptionPrefix - CountCodeInFront, [&] {
                    pushNumberOf(_lowering, copies.count);
                });
                store(start, DescriptionPrefix - ElementsInFront, [&] {
                    _code.constI32(elementsOf(_module, _form.example));
                });
                _code.emit(LocalGet, start);
                _code.constI32(static_cast<int32_t>(DescriptionPrefix));
                _code.emit(I32Add);
                _code.emit(LocalSet, type);
                for (auto const index: std::views::iota(std::size_t { 0 }, count))
                {
                    _code.emit(LocalGet, type);
                    _code.constI32(static_cast<int32_t>(partInFront(index)));
                    _code.emit(I32Sub);
                    _code.emit(LocalGet, _lowering.descriptions()[index]);
                    _code.emitAccess(I32Store, 0);
                }
                // Noted before its fields, as those can have the same type.
                _code.emit(GlobalGet, noted);
                _code.emit(LocalGet, type);
                pushParts();
                _code.emit(Call, helper(_module, "remember", 2 + PartsAtOnce));
                _code.emit(GlobalSet, noted);
                store(type, 0, [&] { _code.constI32(std::to_underlying(_form.kind)); });
                store(type, 4, [&] {
                    if (_form.kind == Kind::List)
                        _code.emit(LocalGet, _lowering.descriptions().front());
                    else
                        _code.constI32(static_cast<int32_t>(_form.cases.size()));
                });
                for (auto const number: std::views::iota(std::size_t { 0 }, _form.cases.size()))
                    writeCase(type, number);
            });
            _code.emit(LocalGet, type);
        }

      private:
        /// @return A new list for `find` and `remember`.
        GlobalRef addList()
        {
            return _module.builder().addGlobal({ .type = wasm::I32, .mutability = wasm::Mutability::Var },
                                               [](ExpressionBuilder& initial) { initial.constI32(0); });
        }

        /// Sets the parts by which a description is found. If they are too many, the first ones are noted
        /// with a key of their own, which then stands for them.
        void joinParts()
        {
            _known.assign_range(_lowering.descriptions());
            if (_known.size() <= PartsAtOnce)
                return;
            auto const groups = addList();
            while (_known.size() > PartsAtOnce)
            {
                auto key = _code.temporary(wasm::I32);
                _code.emit(GlobalGet, groups);
                pushParts();
                _code.emit(Call, helper(_module, "find", 1 + PartsAtOnce));
                _code.emit(LocalTee, key);
                _code.emit(I32Eqz);
                _code.ifThen([&] {
                    allocate(8, key);
                    _code.emit(GlobalGet, groups);
                    _code.emit(LocalGet, key);
                    pushParts();
                    _code.emit(Call, helper(_module, "remember", 2 + PartsAtOnce));
                    _code.emit(GlobalSet, groups);
                });
                _known.erase(_known.begin() + 1, _known.begin() + static_cast<std::ptrdiff_t>(PartsAtOnce));
                _known.front() = key.local();
                _keys.push_back(std::move(key));
            }
        }

        /// Pushes the first of the parts, as many as `find` takes.
        void pushParts()
        {
            for (auto const index: std::views::iota(std::size_t { 0 }, PartsAtOnce))
            {
                if (index < _known.size())
                    _code.emit(LocalGet, _known[index]);
                else
                    _code.constI32(0);
            }
        }

        void allocate(std::size_t size, Local address)
        {
            _code.constI32(static_cast<int32_t>(size));
            _code.emit(Call, helper(_module, "allocate", 1));
            _code.emit(LocalSet, address);
        }

        void store(Local address, std::size_t offset, std::function<void()> const& pushValue)
        {
            _code.emit(LocalGet, address);
            pushValue();
            _code.emitAccess(I32Store, static_cast<uint32_t>(offset));
        }

        void writeCase(Local type, std::size_t number)
        {
            auto const isWhole = _form.cases[number].size() <= DirectSlots;
            auto fields = _form.cases[number];
            if (!isWhole)
                fields.resize(DirectSlots);
            auto const place = _code.temporary(wasm::I32);
            allocate(4 + (4 * (fields.size() + 1)), place);
            store(type, 8 + (4 * number), [&] { _code.emit(LocalGet, place); });
            store(place, 0, [&] { _code.constI32(static_cast<int32_t>(fields.size() + (isWhole ? 0 : 1))); });
            for (auto const index: std::views::iota(std::size_t { 0 }, fields.size()))
                store(place, 4 + (4 * index), [&] {
                    if (auto const* const part = std::get_if<std::size_t>(&fields[index]))
                        _code.emit(LocalGet, _lowering.descriptions()[*part]);
                    else
                        pushDescription(_lowering, std::get<TypeId>(fields[index]));
                });
            if (!isWhole)
                store(place, 4 + (4 * fields.size()), [&] { pushRest(number); });
        }

        /// Pushes the description of the object with the fields that are not in the object of a case, see
        /// DirectSlots.
        void pushRest(std::size_t number)
        {
            auto const& fields = _form.cases[number];
            auto const rest = Form {
                .name = std::format("{} case {} rest", _form.name, number),
                .example = _form.example,
                .kind = Kind::WithCases,
                .parts = _form.parts,
                .cases = { { fields.begin() + static_cast<std::ptrdiff_t>(DirectSlots), fields.end() } },
            };
            for (auto const part: _lowering.descriptions())
                _code.emit(LocalGet, part);
            _code.emit(Call, makerFor(_module, rest));
        }

        ModuleContext& _module;
        FunctionBuilder& _code;
        Form const& _form;
        Lowering _lowering;
        std::vector<Local> _known;    ///< See joinParts().
        std::vector<Temporary> _keys; ///< Those that it made.
    };

    /// Finds the function that makes the descriptions of a form.
    FunctionRef makerFor(ModuleContext& module, Form const& form)
    {
        auto& makers = module.descriptionMakers();
        if (auto const known = makers.find(form.name); known != makers.end())
        {
            // A type that has itself inside with other arguments, such as a list of itself, would have no
            // end.
            auto const grows = [&](TypeId part) {
                return !std::holds_alternative<TypeVariable>(module.tree().types()[part])
                       && hasVariables(module.tree().types(), part);
            };
            if (known->second.state == DescriptionMaker::State::Started
                && std::ranges::any_of(form.parts, grows))
                throw NotCountedYet {
                    "not supported yet: a type that has itself inside with other arguments"
                };
            return known->second.function;
        }
        auto& builder = module.builder();
        auto& code = builder.addFunction(
            builder.internType(wasm::FuncType { .params = std::vector(form.parts.size(), wasm::I32),
                                                .results = { wasm::I32 } }),
            "describe");
        code.at(SourceRange {});
        makers.emplace(form.name, DescriptionMaker { .function = code.ref() });
        MakerBody { module, code, form }.write();
        makers.at(form.name).state = DescriptionMaker::State::Complete;
        return code.ref();
    }

    bool hasVariables(TypeTable const& types, TypeId id)
    {
        auto const inPart = [&](TypeId part) {
            return hasVariables(types, part);
        };
        return std::visit(
            core::Overloaded {
                [](TypeVariable const&) { return true; },
                [&](ListType const& list) { return inPart(list.element); },
                [&](OptionType const& option) { return inPart(option.value); },
                [&](ResultType const& result) { return inPart(result.ok) || inPart(result.error); },
                [&](TupleType const& tuple) { return std::ranges::any_of(tuple.elements, inPart); },
                [&](NamedType const& named) { return std::ranges::any_of(named.arguments, inPart); },
                [](auto const&) { return false; },
            },
            types[id]);
    }

    Local descriptionOf(Lowering const& lowering, uint32_t variable)
    {
        auto const known = lowering.descriptions();
        if (variable >= known.size())
            throw NotCountedYet { "not supported yet: a top-level value for any type" };
        return known[variable];
    }
} // namespace

void pushDescription(Lowering& lowering, TypeId type)
{
    auto& module = lowering.module();
    auto& code = lowering.code();
    auto const& types = module.tree().types();
    if (auto const* const variable = std::get_if<TypeVariable>(&types[type]))
    {
        code.emit(LocalGet, descriptionOf(lowering, variable->index));
        return;
    }
    auto const form = formWithExample(module, type);
    auto const make = [&] {
        for (auto const part: form.parts)
            pushDescription(lowering, part);
        code.emit(Call, makerFor(module, form));
    };
    if (hasVariables(types, type))
    {
        make();
        return;
    }
    auto const global = module.descriptionGlobal(type);
    code.emit(GlobalGet, global);
    code.emit(I32Eqz);
    code.ifThen([&] {
        make();
        code.emit(GlobalSet, global);
    });
    code.emit(GlobalGet, global);
}

void pushDescriptionOf(Lowering& lowering, uint32_t variable)
{
    lowering.code().emit(LocalGet, descriptionOf(lowering, variable));
}

std::optional<int32_t> knownElements(ModuleContext& module, TypeId type)
{
    if (std::holds_alternative<TypeVariable>(module.tree().types()[type]))
        return std::nullopt;
    return elementsOf(module, type);
}

void pushElements(Lowering& lowering, TypeId type)
{
    auto& code = lowering.code();
    auto const* const variable = std::get_if<TypeVariable>(&lowering.module().tree().types()[type]);
    if (variable == nullptr)
    {
        code.constI32(elementsOf(lowering.module(), type));
        return;
    }
    code.emit(LocalGet, descriptionOf(lowering, variable->index));
    code.constI32(static_cast<int32_t>(ElementsInFront));
    code.emit(I32Sub);
    lowering.module().useHeap();
    code.emitAccess(I32Load, 0);
}

void pushHasUsers(Lowering& lowering, uint32_t variable)
{
    auto& code = lowering.code();
    lowering.module().useHeap();
    code.emit(LocalGet, descriptionOf(lowering, variable));
    code.emitAccess(I32Load, 0);
    code.constI32(std::to_underlying(Kind::Text));
    code.emit(I32GeU);
}

} // namespace endo::codegen
