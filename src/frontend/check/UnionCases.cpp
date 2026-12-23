// SPDX-License-Identifier: Apache-2.0
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/check/UnionCases.hpp>

namespace endo::frontend
{

UnionCases::UnionCases(ResolvedFile const& file)
{
    auto const builtin = [](std::string_view name) {
        return TypeRef { .module = std::string { BuiltinModule }, .name = std::string { name } };
    };
    // What is missing is looked for in this order, and `None` is the shorter answer.
    _cases.emplace(builtin("option"),
                   std::vector { UnionCase { .name = "None", .content = CaseContent::Nothing },
                                 UnionCase { .name = "Some", .content = CaseContent::Value } });
    _cases.emplace(builtin("result"),
                   std::vector { UnionCase { .name = "Ok", .content = CaseContent::Value },
                                 UnionCase { .name = "Error", .content = CaseContent::Value } });

    forEachType(file.file.statements, [&](std::string name, syntax::TypeDecl const& type) {
        auto const* const declaration = std::get_if<syntax::UnionDecl>(&type.definition);
        if (declaration == nullptr)
            return;
        auto cases = std::vector<UnionCase> {};
        for (auto const& each: declaration->cases)
            cases.push_back({ .name = each.name.name,
                              .content = each.parts.empty() ? CaseContent::Nothing : CaseContent::Value });
        _cases.emplace(TypeRef { .module = {}, .name = std::move(name) }, std::move(cases));
    });
}

std::span<UnionCase const> UnionCases::find(TypeRef const& type) const
{
    auto const found = _cases.find(type);
    return found == _cases.end() ? std::span<UnionCase const> {} : std::span { found->second };
}

} // namespace endo::frontend
