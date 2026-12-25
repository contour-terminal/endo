// SPDX-License-Identifier: Apache-2.0
#include <cstdint>
#include <format>
#include <ranges>
#include <variant>

#include <frontend/check/FileNames.hpp>
#include <frontend/check/HeldTypes.hpp>
#include <frontend/check/OwnTypes.hpp>

namespace endo::frontend
{

OwnTypes::OwnTypes(RuleInput const& input)
{
    add(input.file.resolved.file.statements, "");
    for (auto const* const module: reachableModules(input.imported))
        for (auto const& [name, type]: module->types)
            if (type.isOwned)
                _names.emplace(module->name, name);
    // Only those that the file has anything to do with.
    auto const& types = input.file.types;
    for (auto const index: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(types.size())))
        if (auto const* const named = std::get_if<typedtree::NamedType>(&types[typedtree::TypeId { index }]);
            named != nullptr && named->module == BuiltinModule)
            if (auto const* const known = input.catalogue.findType(named->name);
                known != nullptr && known->isOwned)
                _names.emplace(named->module, named->name);
}

bool OwnTypes::operator()(typedtree::Type const& type) const
{
    auto const* const named = std::get_if<typedtree::NamedType>(&type);
    return named != nullptr && _names.contains({ named->module, named->name });
}

void OwnTypes::add(std::span<syntax::StmtPtr const> statements, std::string const& prefix)
{
    for (auto const& statement: statements)
        if (auto const* const type = std::get_if<syntax::TypeDecl>(&statement->node))
        {
            if (type->owned)
                _names.emplace("", prefix + type->name.name);
        }
        else if (auto const* const module = std::get_if<syntax::ModuleDecl>(&statement->node))
        {
            add(statementsOf(*module), std::format("{}{}.", prefix, module->name.name));
        }
}

ChangingFields::ChangingFields(RuleInput const& input)
{
    add(input.file.resolved.file.statements, "");
    for (auto const* const module: reachableModules(input.imported))
        for (auto const& [name, type]: module->types)
            for (auto const& field: type.changingFields)
                _fields.emplace(module->name, name, field);
}

bool ChangingFields::canChange(typedtree::NamedType const& record, std::string const& field) const
{
    return _fields.contains({ record.module, record.name, field });
}

void ChangingFields::add(std::span<syntax::StmtPtr const> statements, std::string const& prefix)
{
    for (auto const& statement: statements)
        if (auto const* const type = std::get_if<syntax::TypeDecl>(&statement->node))
        {
            if (auto const* const record = std::get_if<syntax::RecordDecl>(&type->definition))
                for (auto const& field: record->fields)
                    if (field.changing)
                        _fields.emplace("", prefix + type->name.name, field.name);
        }
        else if (auto const* const module = std::get_if<syntax::ModuleDecl>(&statement->node))
        {
            add(statementsOf(*module), std::format("{}{}.", prefix, module->name.name));
        }
}

} // namespace endo::frontend
