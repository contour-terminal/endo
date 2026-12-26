// SPDX-License-Identifier: Apache-2.0
#include <cstdint>
#include <format>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <codegen/FunctionValues.hpp>
#include <codegen/Linking.hpp>
#include <codegen/ModuleBuilder.hpp>

namespace endo::codegen
{

using namespace typedtree;
using enum wasm::Opcode;

namespace
{
    /// The forms in which a binding is exported.
    enum class ExportForm : uint8_t
    {
        Plain,   ///< A value, or a function with its typed result.
        Generic, ///< A function with its result in generic form.
        Object,  ///< A function as a value.
    };

    /// What a binding is exported as. No name in the source has a `#`.
    std::string exportName(std::string_view name, ExportForm form)
    {
        switch (form)
        {
            case ExportForm::Plain: return plainExportName(name);
            case ExportForm::Generic: return std::format("{}#generic", name);
            case ExportForm::Object: return std::format("{}#object", name);
        }
        std::unreachable();
    }

    /// Adds a function that calls @p target and returns its result as @p result says.
    FunctionRef addWrapper(ModuleContext& module,
                           std::string_view name,
                           CallTarget const& target,
                           Representation const& result,
                           SourceRange range)
    {
        auto const signature = signatureOf(target.parameters, result);
        auto& code = module.builder().addFunction(module.builder().internType(signature), name);
        code.at(range);
        for (auto const index:
             std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(signature.params.size())))
            code.emit(LocalGet, code.parameter(index));
        code.emit(Call, target.function);
        changeRepresentation(module, code, target.result, result);
        if (code.ranges().empty())
            code.leaveEmpty();
        return code.ref();
    }

    Lowered exportFunction(ModuleContext& module,
                           BindingId id,
                           std::string_view plainName,
                           Function const& function)
    {
        auto const& tree = module.tree();
        auto const& binding = tree.binding(id);
        auto const& body = tree.expr(function.body);
        auto const& target = module.function(id);
        if (module.isCounted())
        {
            // It gives its result in the only form there is, and whoever wants it as a value makes one.
            module.builder().exportAs(exportName(plainName, ExportForm::Plain), target.function);
            return {};
        }
        auto const plain = representationOf(module, body.type);
        if (!plain)
            return std::unexpected { plain.error() };

        // Both are the function itself if its result is in that form.
        for (auto const& [form, result]: { std::pair { ExportForm::Plain, *plain },
                                           std::pair { ExportForm::Generic, GenericRepresentation } })
        {
            auto const name = exportName(plainName, form);
            module.builder().exportAs(name,
                                      result == target.result
                                          ? target.function
                                          : addWrapper(module, name, target, result, body.range));
        }
        return knownFunction(module, TopLevelRef { id }, {}, binding.type)
            .and_then(
                [&](KnownFunction const& known) { return module.functionValues().of(known, body.range); })
            .transform([&](GlobalRef value) {
                module.builder().exportAs(exportName(plainName, ExportForm::Object), value);
            });
    }

    /// What the tree says of an import that it uses.
    UsedFunction const& usedFunction(ModuleContext const& module, ImportRef const& reference)
    {
        auto const* const used = module.tree().findUsedFunction(reference);
        if (used == nullptr)
            throw BuilderMisuse { std::format("the import '{}' is not listed", reference.name) };
        return *used;
    }

    /// Imports a function of a module whose values are counted, too.
    std::expected<CallTarget, CompileError> importCounted(ModuleContext& module,
                                                          std::string_view from,
                                                          std::string_view name,
                                                          UsedFunction const& used)
    {
        auto target = CallTarget { .descriptions = used.generics.size() };
        auto const& types = module.tree().types();
        auto type = used.type;
        for ([[maybe_unused]] auto const each: std::views::iota(uint32_t { 0 }, used.arity))
        {
            auto const& curried = std::get<FunctionType>(types[type]);
            auto parameter = representationOf(module, curried.parameter);
            if (!parameter)
                return std::unexpected { std::move(parameter).error() };
            target.parameters.push_back(*std::move(parameter));
            type = curried.result;
        }
        return representationOf(module, type).transform([&](Representation const& result) {
            target.result = result;
            target.function = module.builder().importFunction(
                from, exportName(name, ExportForm::Plain), module.builder().internType(signatureOf(target)));
            return target;
        });
    }

    /// Imports the function @p name of the module @p from, to call it.
    std::expected<CallTarget, CompileError> importAs(ModuleContext& module,
                                                     std::string_view from,
                                                     std::string_view name,
                                                     UsedFunction const& used,
                                                     CallPosition position)
    {
        if (module.isCounted())
            return importCounted(module, from, name, used);
        return signatureOf(module, used).transform([&](CallTarget target) {
            auto const isTail = position == CallPosition::Tail;
            if (isTail)
                target.result = GenericRepresentation;
            target.function = module.builder().importFunction(
                from,
                exportName(name, isTail ? ExportForm::Generic : ExportForm::Plain),
                module.builder().internType(signatureOf(target.parameters, target.result)));
            return target;
        });
    }

    /// Imports the function @p name of the module @p from as a value.
    GlobalRef importObject(ModuleContext& module, std::string_view from, std::string_view name)
    {
        return module.builder().importGlobal(
            from,
            exportName(name, ExportForm::Object),
            wasm::GlobalType { .type = refTo(module.runtimeType("function")) });
    }
} // namespace

Lowered exportBinding(ModuleContext& module, BindingId id, std::string_view name)
{
    auto const& binding = module.tree().binding(id);
    if (auto const* const function = std::get_if<Function>(&binding.definition))
        return exportFunction(module, id, name, *function);
    // The value () is nowhere, and whoever imports it knows that.
    if (auto const global = module.value(id).global())
        module.builder().exportAs(exportName(name, ExportForm::Plain), *global);
    return {};
}

std::expected<CallTarget, CompileError> importFunction(ModuleContext& module,
                                                       ImportRef const& reference,
                                                       CallPosition position)
{
    return importAs(module, reference.module, reference.name, usedFunction(module, reference), position);
}

std::expected<CallTarget, CompileError> importFunction(ModuleContext& module,
                                                       Builtin const& builtin,
                                                       UsedFunction const& used,
                                                       CallPosition position)
{
    return importAs(module, builtin.module, builtin.import, used, position);
}

GlobalRef importFunctionValue(ModuleContext& module, ImportRef const& reference)
{
    return importObject(module, reference.module, reference.name);
}

GlobalRef importFunctionValue(ModuleContext& module, Builtin const& builtin)
{
    return importObject(module, builtin.module, builtin.import);
}

std::expected<LocalStorage, CompileError> importValue(ModuleContext& module, ImportRef const& reference)
{
    return representationOf(module, usedFunction(module, reference).type)
        .transform([&](Representation const& representation) {
            auto place = LocalStorage::Place {};
            if (representation.layout != Layout::Nothing)
                place = module.builder().importGlobal(
                    reference.module,
                    exportName(reference.name, ExportForm::Plain),
                    wasm::GlobalType { .type = LocalStorage::slotType(representation),
                                       .mutability = wasm::Mutability::Var });
            return LocalStorage { place, representation };
        });
}

} // namespace endo::codegen
