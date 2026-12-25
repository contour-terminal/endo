// SPDX-License-Identifier: Apache-2.0
#include <format>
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

} // namespace endo::frontend
