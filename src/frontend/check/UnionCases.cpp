// SPDX-License-Identifier: Apache-2.0
#include <cstddef>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/check/UnionCases.hpp>

namespace endo::frontend
{

namespace
{
    /// @return The modules in front of a name, with a dot behind each.
    [[nodiscard]] std::string pathIn(std::string_view name)
    {
        return std::string { name.substr(0, name.rfind('.') + 1) };
    }

    [[nodiscard]] CaseContent contentOf(std::size_t parts)
    {
        return parts == 0 ? CaseContent::Nothing : CaseContent::Value;
    }
} // namespace

UnionCases::UnionCases(ResolvedFile const& file, ModuleExports const& imported)
{
    auto const builtin = [](std::string_view name) {
        return TypeRef { .module = std::string { BuiltinModule }, .name = std::string { name } };
    };
    // What is missing is looked for in this order, and `None` is the shorter answer.
    _unions.emplace(builtin("option"),
                    Union { .cases = { UnionCase { .name = "None", .content = CaseContent::Nothing },
                                       UnionCase { .name = "Some", .content = CaseContent::Value } },
                            .path = {} });
    _unions.emplace(builtin("result"),
                    Union { .cases = { UnionCase { .name = "Ok", .content = CaseContent::Value },
                                       UnionCase { .name = "Error", .content = CaseContent::Value } },
                            .path = {} });

    forEachType(file.file.statements, [&](std::string name, syntax::TypeDecl const& type) {
        auto const* const declaration = std::get_if<syntax::UnionDecl>(&type.definition);
        if (declaration == nullptr)
            return;
        auto cases = std::vector<UnionCase> {};
        for (auto const& each: declaration->cases)
            cases.push_back({ .name = each.name.name, .content = contentOf(each.parts.size()) });
        auto path = pathIn(name);
        _unions.emplace(TypeRef { .module = {}, .name = std::move(name) },
                        Union { .cases = std::move(cases), .path = std::move(path) });
    });

    for (auto const& [name, module]: imported)
        for (auto const& [typeName, type]: module->types)
        {
            // Without parts, its declaration has an error, which has been reported there.
            auto const* const parts =
                type.parts ? std::get_if<std::vector<CaseParts>>(&type.parts->definition) : nullptr;
            if (parts == nullptr)
                continue;
            auto cases = std::vector<UnionCase> {};
            for (auto const& each: *parts)
                cases.push_back({ .name = each.name, .content = contentOf(each.parts.size()) });
            _unions.emplace(
                TypeRef { .module = module->name, .name = typeName },
                Union { .cases = std::move(cases), .path = std::format("{}.{}", name, pathIn(typeName)) });
        }
}

std::span<UnionCase const> UnionCases::find(TypeRef const& type) const
{
    auto const found = _unions.find(type);
    return found == _unions.end() ? std::span<UnionCase const> {} : std::span { found->second.cases };
}

std::string_view UnionCases::pathOf(TypeRef const& type) const
{
    auto const found = _unions.find(type);
    return found == _unions.end() ? std::string_view {} : std::string_view { found->second.path };
}

} // namespace endo::frontend
