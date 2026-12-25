// SPDX-License-Identifier: Apache-2.0
#include <core/Overloaded.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <iterator>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>
#include <variant>

#include <codegen/Lowering.hpp>
#include <codegen/ModuleBuilder.hpp>
#include <codegen/Objects.hpp>

namespace endo::codegen
{

using namespace typedtree;
using runtime::ObjectKind;
using enum wasm::Opcode;

namespace
{
    /// How values stand in a field that is not declared with a number type.
    constexpr auto GenericField =
        Representation { .layout = Layout::Generic, .value = GenericValue, .runtimeType = {} };

    /// How a field with the declared type @p type looks. It has to be the same in all modules, whatever
    /// stands for the type variables, and for every type that a later version supports.
    Representation fieldRepresentation(ModuleContext& module, TypeId type)
    {
        auto const* const primitive = std::get_if<PrimitiveType>(&module.tree().types()[type]);
        if (primitive == nullptr)
            return GenericField;
        switch (primitiveInfo(primitive->primitive).numberClass)
        {
            case NumberClass::Signed:
            case NumberClass::Unsigned:
            case NumberClass::Float: return representationOf(module, type).value();
            case NumberClass::BigInt:
            case NumberClass::None: break;
        }
        return GenericField;
    }

    /// The struct with the fields @p fields.
    ObjectLayout layoutOf(ModuleContext& module, std::vector<Representation> fields)
    {
        auto const field = [](wasm::ValueType const& type) {
            return wasm::FieldType { .storage = { .value = type }, .mutability = wasm::Mutability::Const };
        };
        auto structure = wasm::StructType { .fields = { field(refTo(module.runtimeType("descriptor"))) } };
        std::ranges::transform(fields, std::back_inserter(structure.fields), field, &Representation::value);
        auto const type = module.builder().internType(wasm::SubType {
            .finality = wasm::Finality::Final,
            .supertype = std::to_underlying(module.runtimeType("object")),
            .composite = std::move(structure),
        });
        return { .type = type, .fields = std::move(fields) };
    }

    /// The struct of a declared form.
    ObjectLayout layoutOf(ModuleContext& module, std::span<Field const> fields)
    {
        return layoutOf(module, fields | std::views::transform([&](Field const& field) {
                                    return fieldRepresentation(module, field.type);
                                }) | std::ranges::to<std::vector>());
    }

    std::vector<std::string> namesOf(std::span<Field const> fields)
    {
        return fields | std::views::transform(&Field::name) | std::ranges::to<std::vector>();
    }

    /// A form of a type that no module declares; its fields have no names and are generic.
    ObjectForm undeclaredForm(ModuleContext& module, ObjectForm form, std::size_t fieldCount)
    {
        form.fieldNames.resize(fieldCount);
        form.layout = layoutOf(module, std::vector(fieldCount, GenericField));
        return form;
    }

    /// The form of a case, of a type that no module declares.
    ObjectForm undeclaredCase(ModuleContext& module,
                              std::string_view type,
                              uint32_t number,
                              std::string_view name,
                              std::size_t fieldCount)
    {
        return undeclaredForm(module,
                              ObjectForm { .kind = ObjectKind::Case,
                                           .module = std::nullopt,
                                           .typeName = std::string { type },
                                           .caseName = std::string { name },
                                           .caseNumber = number,
                                           .fieldNames = {},
                                           .layout = {} },
                              fieldCount);
    }

    /// A built-in record that is printed in a way of its own.
    struct SpecialRecord
    {
        std::string_view name; ///< Its name.
        ObjectKind kind {};    ///< What its descriptor says.
    };

    constexpr auto SpecialRecords = std::to_array<SpecialRecord>({
        { .name = "Size", .kind = ObjectKind::Size },
        { .name = "TimeSpan", .kind = ObjectKind::TimeSpan },
        { .name = "DateTime", .kind = ObjectKind::DateTime },
        { .name = "FileMode", .kind = ObjectKind::FileMode },
        { .name = "Markdown", .kind = ObjectKind::Markdown },
    });

    /// What the descriptor of a record says.
    ObjectKind kindOfRecord(TypeDecl const& declaration)
    {
        auto const rows = std::span { SpecialRecords };
        auto const row = std::ranges::find(rows, declaration.name, &SpecialRecord::name);
        return declaration.module == BuiltinModule && row != rows.end() ? row->kind : ObjectKind::Record;
    }

    /// The forms of a declared type.
    std::vector<ObjectForm> formsOf(ModuleContext& module, TypeDecl const& declaration)
    {
        auto const form =
            [&](ObjectKind kind, std::string_view caseName, std::size_t number, auto const& fields) {
                return ObjectForm {
                    .kind = kind,
                    .module = declaration.module,
                    .typeName = declaration.name,
                    .caseName = std::string { caseName },
                    .caseNumber = static_cast<uint32_t>(number),
                    .fieldNames = namesOf(fields),
                    .layout = layoutOf(module, std::span<Field const> { fields }),
                };
            };
        auto forms = std::vector<ObjectForm> {};
        std::visit(core::Overloaded {
                       [&](RecordDecl const& record) {
                           forms.push_back(form(kindOfRecord(declaration), {}, 0, record.fields));
                       },
                       [&](UnionDecl const& alternatives) {
                           for (auto const& alternative: alternatives.cases)
                               forms.push_back(form(
                                   ObjectKind::Case, alternative.name, forms.size(), alternative.fields));
                       },
                       [](OpaqueDecl const&) {},
                   },
                   declaration.definition);
        return forms;
    }

    /// Pushes a string constant, as `array.new_data` cannot stand in a global's initial value.
    void pushString(ExpressionBuilder& code, TypeRef string, std::string_view text)
    {
        for (auto const byte: std::as_bytes(std::span { text }))
            code.constI32(std::to_integer<int32_t>(byte));
        code.emit(ArrayNewFixed, string, static_cast<uint32_t>(text.size()));
    }

    /// What the module that declares a type exports the descriptor of @p form as. No name in the source has a
    /// `#`.
    std::string descriptorName(ObjectForm const& form)
    {
        return form.kind == ObjectKind::Case ? std::format("{}#descriptor#{}", form.typeName, form.caseName)
                                             : std::format("{}#descriptor", form.typeName);
    }
} // namespace

uint32_t ObjectForm::positionOf(std::string const& name) const
{
    auto const found = std::ranges::find(fieldNames, name);
    if (found == fieldNames.end())
        throw BuilderMisuse { std::format("the type {} has no field '{}'", typeName, name) };
    return static_cast<uint32_t>(std::ranges::distance(fieldNames.begin(), found));
}

std::vector<ObjectForm> formsOf(ModuleContext& module, TypeId id)
{
    return std::visit(core::Overloaded {
                          [&](TupleType const& tuple) {
                              return std::vector { undeclaredForm(
                                  module, ObjectForm { .kind = ObjectKind::Tuple }, tuple.elements.size()) };
                          },
                          [&](OptionType const&) {
                              return std::vector { undeclaredCase(module, "option", 0, "Some", 1),
                                                   undeclaredCase(module, "option", 1, "None", 0) };
                          },
                          [&](ResultType const&) {
                              return std::vector { undeclaredCase(module, "result", 0, "Ok", 1),
                                                   undeclaredCase(module, "result", 1, "Error", 1) };
                          },
                          [&](NamedType const& named) {
                              return formsOf(module, *module.tree().findTypeDecl(named.module, named.name));
                          },
                          [](auto const&) -> std::vector<ObjectForm> {
                              throw BuilderMisuse { "a type was taken for one of objects" };
                          },
                      },
                      module.tree().types()[id]);
}

ObjectForm opaqueForm(ModuleContext& module, std::string_view name)
{
    // As objectForms() in runtime/Descriptions.cpp has it.
    return ObjectForm {
        .kind = ObjectKind::Opaque,
        .module = std::string { BuiltinModule },
        .typeName = std::string { name },
        .fieldNames = { std::string {} },
        .layout = layoutOf(
            module,
            { Representation { .layout = Layout::Unboxed, .value = wasm::I64, .runtimeType = "box_i64" } }),
    };
}

// ---- Objects

std::expected<void, CompileError> Objects::defineDeclared()
{
    for (auto const& declaration: _module.tree().typeDecls())
        for (auto const& form: formsOf(_module, declaration))
            if (auto const defined = descriptor(form); !defined)
                return std::unexpected { defined.error() };
    return {};
}

std::expected<GlobalRef, CompileError> Objects::descriptor(ObjectForm const& form)
{
    auto const key = keyOf(form);
    if (auto const known = _descriptors.find(key); known != _descriptors.end())
        return known->second;

    auto const isDeclaredHere = [&](TypeDecl const& declaration) {
        return declaration.module == form.module && declaration.name == form.typeName;
    };
    auto global = GlobalRef {};
    // A built-in type has a descriptor in every module that needs one, as nobody declares it.
    if (!form.module || *form.module == BuiltinModule)
    {
        global = define(form);
    }
    else if (std::ranges::any_of(_module.tree().typeDecls(), isDeclaredHere))
    {
        global = define(form);
        _module.builder().exportAs(descriptorName(form), global);
    }
    else
    {
        global = _module.builder().importGlobal(
            *form.module,
            descriptorName(form),
            wasm::GlobalType { .type = refTo(_module.runtimeType("descriptor")) });
    }
    _descriptors.emplace(key, global);
    return global;
}

std::expected<GlobalRef, CompileError> Objects::constant(ObjectForm const& form)
{
    if (!form.layout.fields.empty())
        throw BuilderMisuse { "an object with fields is no constant" };
    auto const key = keyOf(form);
    if (auto const known = _constants.find(key); known != _constants.end())
        return known->second;
    return descriptor(form).transform([&](GlobalRef describedBy) {
        auto const type = form.layout.type;
        auto const global = _module.builder().addGlobal(wasm::GlobalType { .type = refTo(type) },
                                                        [&](ExpressionBuilder& value) {
                                                            value.emit(GlobalGet, describedBy);
                                                            value.emit(StructNew, type);
                                                        });
        return _constants.emplace(key, global).first->second;
    });
}

Objects::Key Objects::keyOf(ObjectForm const& form)
{
    return { form.module, form.typeName, form.caseName, form.fieldNames.size() };
}

GlobalRef Objects::define(ObjectForm const& form)
{
    auto const string = _module.runtimeType("string");
    auto const strings = _module.runtimeType("strings");
    auto const type = _module.runtimeType("descriptor");
    auto const unpacker = unpack(form.layout);
    return _module.builder().addGlobal(
        wasm::GlobalType { .type = refTo(type) }, [&](ExpressionBuilder& value) {
            // In the order of DescriptorField.
            value.constI32(std::to_underlying(form.kind));
            pushString(value, string, form.typeName);
            pushString(value, string, form.caseName);
            value.constI32(static_cast<int32_t>(form.caseNumber));
            for (auto const& name: form.fieldNames)
                pushString(value, string, name);
            value.emit(ArrayNewFixed, strings, static_cast<uint32_t>(form.fieldNames.size()));
            value.emit(RefFunc, unpacker);
            value.emit(StructNew, type);
        });
}

FunctionRef Objects::unpack(ObjectLayout const& layout)
{
    auto key =
        layout.fields | std::views::transform(&Representation::runtimeType) | std::ranges::to<std::vector>();
    if (auto const known = _unpack.find(key); known != _unpack.end())
        return known->second;

    auto& code = _module.builder().addFunction(_module.runtimeType("unpack"), "unpack");
    for (auto const field: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(layout.fields.size())))
    {
        code.emit(LocalGet, code.parameter(0));
        code.emit(RefCast, refTo(layout.type));
        readField(_module, code, layout, field, GenericField);
    }
    code.emit(ArrayNewFixed, _module.runtimeType("values"), static_cast<uint32_t>(layout.fields.size()));
    return _unpack.emplace(std::move(key), code.ref()).first->second;
}

FunctionRef Objects::pack(ObjectLayout const& layout)
{
    auto key =
        layout.fields | std::views::transform(&Representation::runtimeType) | std::ranges::to<std::vector>();
    if (auto const known = _pack.find(key); known != _pack.end())
        return known->second;

    // Its parameters: the descriptor, the values, and where the first one stands.
    auto& code = _module.builder().addFunction(_module.threadsType("pack"), "pack");
    code.emit(LocalGet, code.parameter(0));
    for (auto const& [index, field]: std::views::zip(std::views::iota(0), layout.fields))
    {
        code.emit(LocalGet, code.parameter(1));
        code.emit(LocalGet, code.parameter(2));
        code.constI32(index);
        code.emit(I32Add);
        code.emit(ArrayGet, _module.runtimeType("arguments"));
        changeRepresentation(_module, code, GenericField, field);
    }
    code.emit(StructNew, layout.type);
    return _pack.emplace(std::move(key), code.ref()).first->second;
}

// ---- Reading

void readCell(ModuleContext& module, FunctionBuilder& code, CellField field)
{
    code.emit(StructGet, module.runtimeType("cell"), uint32_t { std::to_underlying(field) });
}

void readCaseNumber(ModuleContext& module, FunctionBuilder& code)
{
    // The descriptor is the only field that `$object` has.
    code.emit(StructGet, module.runtimeType("object"), 0);
    code.emit(StructGet,
              module.runtimeType("descriptor"),
              uint32_t { std::to_underlying(DescriptorField::CaseNumber) });
}

void readField(ModuleContext& module,
               FunctionBuilder& code,
               ObjectLayout const& layout,
               uint32_t field,
               Representation const& wanted)
{
    code.emit(StructGet, layout.type, ObjectLayout::indexOf(field));
    changeRepresentation(module, code, layout.fields.at(field), wanted);
}

} // namespace endo::codegen
