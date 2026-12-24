// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstddef>
#include <map>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/check/Inferrer.hpp>

/// What other files define.
namespace endo::frontend
{

InferredScheme Inferrer::importPart(std::optional<Scheme> const& type)
{
    if (type)
        return _unifier.import(*type);
    return { .type = _unifier.function(_unifier.any(), _unifier.any()), .variables = {} };
}

void Inferrer::declareImports()
{
    auto todo = std::vector<ModuleInterface const*> {};
    auto known = std::set<std::string_view> {}; // One file can be imported under several names.
    auto const add = [&](ModuleInterface const& module, TypeOrigin origin) {
        if (!known.insert(module.name).second)
            return;
        declareImported(module, origin);
        todo.push_back(&module);
    };
    for (auto const& module: _imported | std::views::values)
        add(*module, TypeOrigin::Program);
    while (!todo.empty())
    {
        auto const* const next = todo.back();
        todo.pop_back();
        for (auto const& module: next->imports)
            add(*module, TypeOrigin::Reached);
    }
}

void Inferrer::declareImported(ModuleInterface const& module, TypeOrigin origin)
{
    auto const partsFrom = [&](std::vector<TypePart> const& parts) {
        return parts | std::views::transform([&](TypePart const& part) {
                   return DeclaredField { .name = part.name, .type = importPart(part.type) };
               })
               | std::ranges::to<std::vector>();
    };
    _declared.addFile(module.name, module.file);
    for (auto const& [name, type]: module.types)
    {
        if (!type.parts)
            continue; // Its declaration has an error, which has been reported there.
        auto const typeName = TypeName { .module = module.name, .name = name };
        auto parameters = TypeParameters {};
        for (auto const& [kind, valueType]: std::views::zip(type.parameters, type.parts->valueTypes))
        {
            auto const ofValues = valueType ? _unifier.import(*valueType).type : _unifier.any();
            parameters.push_back(kind == ParameterKind::Value ? std::optional { ofValues } : std::nullopt);
        }
        _declared.addName(typeName, std::move(parameters));

        auto const& definition = type.parts->definition;
        if (auto const* const fields = std::get_if<std::vector<TypePart>>(&definition))
        {
            auto const count = std::ranges::count(type.parameters, ParameterKind::Type);
            _declared.add(DeclaredRecord { .name = typeName,
                                           .origin = origin,
                                           .parameters = static_cast<std::size_t>(count),
                                           .fields = partsFrom(*fields) });
        }
        else if (auto const* const cases = std::get_if<std::vector<CaseParts>>(&definition))
        {
            auto declared = DeclaredUnion { .name = typeName, .cases = {} };
            for (auto const& each: *cases)
                declared.cases.push_back(
                    { .name = each.name,
                      .parts = partsFrom(each.parts),
                      // Whoever uses a case that holds something relies on the type of a function.
                      .make = each.make || !each.parts.empty()
                                  ? importPart(each.make)
                                  : InferredScheme { .type = _unifier.any(), .variables = {} } });
            _declared.add(std::move(declared));
        }
        else
        {
            auto const& functions = std::get<ConversionParts>(definition);
            _declared.add(DeclaredAlias { .name = typeName,
                                          .base = importPart(functions.base),
                                          .make = importPart(functions.make),
                                          .tryToMake = importPart(functions.tryToMake) });
        }
    }
}

void Inferrer::defineImports()
{
    auto modules = std::map<std::string_view, ModuleInterface const*> {};
    for (auto const& module: _imported | std::views::values)
        modules.emplace(module->name, module.get());
    for (auto const& target: _file.targets | std::views::values)
    {
        auto const* const import = std::get_if<ImportRef>(&target);
        if (import == nullptr || _importedValues.contains(*import))
            continue;
        auto const& value = modules.at(import->module)->values.at(import->name);
        if (!value.type)
            continue; // Its definition has an error, which has been reported there.
        auto const canBeSet =
            value.isMutable || value.kind == ValueKind::WriteOnly || value.kind == ValueKind::ReadWrite;
        _importedValues.emplace(*import,
                                Definition { .scheme = _unifier.import(*value.type),
                                             .mutability = canBeSet ? Mutability::Mutable : Mutability::Fixed,
                                             .fixedArguments = value.fixedArguments,
                                             .open = {} });
    }
}

} // namespace endo::frontend
