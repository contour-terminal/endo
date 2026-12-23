// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <codegen/Lowering.hpp>
#include <codegen/Objects.hpp>
#include <runtime/RuntimeModule.hpp>

/// @file LoweringPrompt.cpp
/// The built-ins of the prompt. Only the shell knows the properties, and it does not know the values of
/// programs, so each value crosses by the type that the call has.

namespace endo::codegen
{

using namespace typedtree;
using enum wasm::Opcode;
using runtime::PropertyNumber;

namespace
{
    constexpr auto AnyArray = wasm::ValueType { .kind = wasm::ValueKind::Ref,
                                                .nullable = wasm::Nullable::No,
                                                .heap = { .kind = wasm::AbstractHeapType::Array } };

    constexpr auto AnyStruct = wasm::ValueType { .kind = wasm::ValueKind::Ref,
                                                 .nullable = wasm::Nullable::No,
                                                 .heap = { .kind = wasm::AbstractHeapType::Struct } };
    /// A list, whose empty one is null.
    constexpr auto AnyList = wasm::ValueType { .kind = wasm::ValueKind::Ref,
                                               .nullable = wasm::Nullable::Yes,
                                               .heap = { .kind = wasm::AbstractHeapType::Struct } };

    /// How the values of a property cross.
    struct Crossing
    {
        std::optional<PropertyNumber> number; ///< As a number of this kind; nothing for a `str`.
        std::vector<ObjectForm> cases;        ///< The cases of a union, by their number; else empty.
    };

    /// How the values of the type @p id cross; or the error that no property has such a type.
    std::expected<Crossing, CompileError> crossingOf(Lowering& lowering, TypeId id)
    {
        auto& module = lowering.module();
        auto const& tree = module.tree();
        auto const& type = tree.types()[id];
        if (auto const* const primitive = std::get_if<PrimitiveType>(&type))
        {
            if (primitive->primitive == Primitive::Str)
                return Crossing {};
            if (primitive->primitive == Primitive::Bool)
                return Crossing { .number = PropertyNumber::Bool, .cases = {} };
            if (primitive->primitive == Primitive::I64)
                return Crossing { .number = PropertyNumber::Integer, .cases = {} };
        }
        if (auto const* const named = std::get_if<NamedType>(&type))
            if (auto const* const declared = tree.findTypeDecl(named->module, named->name);
                declared != nullptr && std::holds_alternative<UnionDecl>(declared->definition))
            {
                auto cases = formsOf(module, id);
                if (std::ranges::all_of(cases, [](auto const& it) { return it.fieldNames.empty(); }))
                    return Crossing { .number = PropertyNumber::Case, .cases = std::move(cases) };
            }
        return notSupported("a property of the shell with a type other than bool, i64, str or a union "
                            "whose cases have no fields");
    }

    void callHost(Lowering& lowering, std::string_view name, wasm::FuncType const& type)
    {
        lowering.call(lowering.module().hostFunction(name, type));
    }

    Lowered lowerLastExitCode(Lowering& lowering, Expr const& /*expr*/)
    {
        callHost(lowering, "prompt_last_exit_code", { .params = {}, .results = { wasm::I64 } });
        return {};
    }

    Lowered lowerSet(Lowering& lowering, Expr const& expr)
    {
        auto const crossing = crossingOf(lowering, lowering.expr(expr.children[1]).type);
        if (!crossing)
            return std::unexpected { crossing.error() };
        auto& code = lowering.code();
        if (auto lowered = lowering.lower(expr.children[0]); !lowered)
            return lowered;
        if (crossing->number)
            code.constI32(std::to_underlying(*crossing->number));
        return lowering.lower(expr.children[1]).transform([&] {
            if (!crossing->number)
            {
                callHost(lowering, "prompt_set_text", { .params = { AnyArray, AnyArray }, .results = {} });
                return;
            }
            if (*crossing->number == PropertyNumber::Case)
                readCaseNumber(lowering.module(), code);
            if (*crossing->number != PropertyNumber::Integer)
                code.emit(I64ExtendI32U);
            callHost(lowering,
                     "prompt_set_number",
                     { .params = { AnyArray, wasm::I32, wasm::I64 }, .results = {} });
        });
    }

    /// Replaces the number of a case on the stack, an `i64`, with the case. A number that the union does not
    /// have is a mistake of the shell and ends the program with a trap.
    Lowered pushCase(Lowering& lowering, std::span<ObjectForm const> cases)
    {
        auto& code = lowering.code();
        auto const type = refTo(cases.front().layout.type);
        auto const number = code.temporary(wasm::I64);
        code.emit(LocalSet, number);
        return code.block(type, [&](Label found) -> Lowered {
            for (auto const& it: cases)
            {
                auto const constant = lowering.module().objects().constant(it);
                if (!constant)
                    return std::unexpected { constant.error() };
                code.emit(LocalGet, number);
                code.constI64(int64_t { it.caseNumber });
                code.emit(I64Eq);
                code.ifThen([&] {
                    code.emit(GlobalGet, *constant);
                    code.branch(found);
                });
            }
            code.emit(Unreachable);
            return {};
        });
    }

    Lowered lowerGet(Lowering& lowering, Expr const& expr)
    {
        auto const crossing = crossingOf(lowering, expr.type);
        if (!crossing)
            return std::unexpected { crossing.error() };
        auto& code = lowering.code();
        if (auto lowered = lowering.lower(expr.children[0]); !lowered)
            return lowered;
        if (!crossing->number)
        {
            callHost(lowering, "prompt_get_text", { .params = { AnyArray }, .results = { AnyArray } });
            code.emit(RefCast, refTo(lowering.module().runtimeType("string")));
            return {};
        }
        code.constI32(std::to_underlying(*crossing->number));
        callHost(
            lowering, "prompt_get_number", { .params = { AnyArray, wasm::I32 }, .results = { wasm::I64 } });
        if (*crossing->number == PropertyNumber::Case)
            return pushCase(lowering, crossing->cases);
        if (*crossing->number == PropertyNumber::Bool)
            code.emit(I32WrapI64);
        return {};
    }

    Lowered lowerSetFunction(Lowering& lowering, Expr const& expr)
    {
        return lowering.lowerAll(expr.children).transform([&] {
            callHost(lowering, "prompt_set_function", { .params = { AnyArray, AnyStruct }, .results = {} });
        });
    }

    // ---- Showing values

    /// The declaration of the type @p id if it is a record of the module `builtin`; else null.
    TypeDecl const* builtinRecord(Tree const& tree, TypeId id)
    {
        auto const* const named = std::get_if<NamedType>(&tree.types()[id]);
        return named != nullptr && named->module == BuiltinModule
                   ? tree.findTypeDecl(named->module, named->name)
                   : nullptr;
    }

    /// What a column with the values of a type is.
    runtime::ColumnKind columnKind(Tree const& tree, TypeId id)
    {
        using enum runtime::ColumnKind;

        struct Row
        {
            std::string_view name;
            runtime::ColumnKind kind;
        };

        constexpr auto Records = std::to_array<Row>({
            { .name = "Size", .kind = Size },
            { .name = "DateTime", .kind = Time },
            { .name = "FileMode", .kind = Mode },
        });
        if (auto const* const primitive = std::get_if<PrimitiveType>(&tree.types()[id]))
        {
            if (primitive->primitive == Primitive::Bool)
                return Bool;
            return primitiveInfo(primitive->primitive).numberClass == NumberClass::None ? Text : Number;
        }
        if (auto const* const record = builtinRecord(tree, id))
        {
            auto const rows = std::span { Records };
            auto const row = std::ranges::find(rows, record->name, &Row::name);
            if (row != rows.end())
                return row->kind;
        }
        return Text;
    }

    /// The table that shows a list with elements of the type @p element; nothing if they are neither tuples
    /// nor records with fields.
    std::optional<TableDescription> tableOf(ModuleContext& module, TypeId element)
    {
        auto const& tree = module.tree();
        auto const& type = tree.types()[element];
        auto table = TableDescription {};
        if (auto const* const tuple = std::get_if<TupleType>(&type))
        {
            for (auto const& [index, part]: std::views::enumerate(tuple->elements))
                table.columns.push_back(
                    { .name = std::to_string(index + 1), .kind = columnKind(tree, part) });
            return table;
        }
        auto const* const named = std::get_if<NamedType>(&type);
        if (named == nullptr)
            return std::nullopt;
        auto const& declared = *tree.findTypeDecl(named->module, named->name);
        auto const* const record = std::get_if<RecordDecl>(&declared.definition);
        // Those that print in a way of their own are no records here.
        if (record == nullptr || record->fields.empty()
            || formsOf(module, element).front().kind != runtime::ObjectKind::Record)
            return std::nullopt;
        for (auto const& field: record->fields)
        {
            auto const* const variable = std::get_if<TypeVariable>(&tree.types()[field.type]);
            table.columns.push_back(
                { .name = field.name,
                  .kind = columnKind(
                      tree, variable != nullptr ? named->arguments.at(variable->index) : field.type) });
        }
        table.hasFiles = named->module == BuiltinModule && named->name == "FileInfo";
        // The others say how a file looks and where it is.
        constexpr auto ShownOfFile = std::size_t { 4 };
        if (table.hasFiles)
            table.columns.resize(ShownOfFile);
        return table;
    }

    /// Shows the list on the stack as a table, or as text if nobody shows tables.
    void showTable(Lowering& lowering, TableDescription table)
    {
        auto& code = lowering.code();
        auto& module = lowering.module();
        auto const list = code.temporary(refOrNullTo(module.runtimeType("cell")));
        auto const columns = static_cast<int32_t>(table.columns.size());
        auto const hasFiles = table.hasFiles;
        auto const number = module.addTable(std::move(table));
        code.emit(LocalSet, list);
        callHost(lowering, "prompt_shows_tables", { .params = {}, .results = { wasm::I32 } });
        code.ifElse(
            {},
            [&] {
                code.emit(GlobalGet, module.moduleNumber());
                code.constI32(static_cast<int32_t>(number));
                code.emit(LocalGet, list);
                code.constI32(columns);
                lowering.call(module.runtimeFunction("table_cells"));
                if (hasFiles)
                    code.emit(LocalGet, list);
                else
                    code.emit(RefNull, refOrNullTo(module.runtimeType("cell")));
                callHost(lowering,
                         "prompt_show_table",
                         { .params = { wasm::I32, wasm::I32, AnyArray, AnyList }, .results = {} });
            },
            [&] {
                code.emit(LocalGet, list);
                lowering.call(module.runtimeFunction("show"));
            });
    }

    Lowered lowerShow(Lowering& lowering, Expr const& expr)
    {
        auto& module = lowering.module();
        auto const& tree = module.tree();
        auto const value = expr.children.front();
        auto const id = lowering.expr(value).type;
        auto const& type = tree.types()[id];
        if (type == Type { PrimitiveType { Primitive::Unit } })
            return lowering.lower(value);
        if (auto const* const record = builtinRecord(tree, id);
            record != nullptr && record->name == "Markdown")
            return lowering.lower(value).transform([&] {
                readField(
                    module,
                    lowering.code(),
                    formsOf(module, id).front().layout,
                    0,
                    representationOf(module, std::get<RecordDecl>(record->definition).fields.front().type)
                        .value());
                callHost(lowering, "prompt_show_markdown", { .params = { AnyArray }, .results = {} });
            });
        if (auto const* const list = std::get_if<ListType>(&type))
            if (auto table = tableOf(module, list->element))
                return lowering.lower(value).transform([&] { showTable(lowering, *std::move(table)); });
        return lowering.lowerAs(value, GenericRepresentation).transform([&] {
            lowering.call(module.runtimeFunction("show"));
        });
    }

    constexpr auto BuiltinRules = std::to_array<BuiltinRule>({
        { .name = "Prompt.get", .lower = lowerGet },
        { .name = "Prompt.lastExitCode", .lower = lowerLastExitCode },
        { .name = "Prompt.set", .lower = lowerSet },
        { .name = "Prompt.setFunction", .lower = lowerSetFunction },
        { .name = "Prompt.show", .lower = lowerShow },
    });
} // namespace

std::span<BuiltinRule const> promptBuiltins() noexcept
{
    return BuiltinRules;
}

} // namespace endo::codegen
