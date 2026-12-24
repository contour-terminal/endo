// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstddef>
#include <format>
#include <functional>
#include <iterator>
#include <map>
#include <ranges>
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

UnionCases::UnionCases(ResolvedFile const& file, Catalogue const& catalogue, ModuleExports const& imported)
{
    auto own = Unions {};
    forEachType(file.file.statements, [&](std::string name, syntax::TypeDecl const& type) {
        auto const* const declaration = std::get_if<syntax::UnionDecl>(&type.definition);
        if (declaration == nullptr)
            return;
        auto cases = std::vector<UnionCase> {};
        for (auto const& each: declaration->cases)
            cases.push_back({ .name = each.name.name, .content = contentOf(each.parts.size()) });
        own.emplace_back(TypeRef { .module = {}, .name = std::move(name) }, std::move(cases));
    });
    add(std::move(own), {});

    for (auto const& [name, module]: imported)
    {
        auto unions = Unions {};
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
            unions.emplace_back(TypeRef { .module = module->name, .name = typeName }, std::move(cases));
        }
        // The names of earlier commands stand alone.
        add(std::move(unions), isSession(name) ? std::string {} : name + ".");
    }

    // Nothing but the type can stand in front of these cases, see CaseScope::InType. So their names never
    // mean another case, and they are not in `_names`.
    for (auto const& type: catalogue.types())
    {
        auto const* const declaration = type.declaration == nullptr
                                            ? nullptr
                                            : std::get_if<syntax::UnionDecl>(&type.declaration->definition);
        if (declaration == nullptr)
            continue;
        auto cases = std::vector<UnionCase> {};
        for (auto const& each: declaration->cases)
            cases.push_back({ .name = each.name.name,
                              .content = contentOf(each.parts.size()),
                              .clearName = std::format("{}.{}", type.name, each.name.name) });
        _unions.emplace(TypeRef { .module = std::string { BuiltinModule }, .name = type.name },
                        std::move(cases));
    }

    // The types of the language cannot stand in front of a case. What is missing is looked for in this order,
    // and `None` is the shorter answer.
    auto const addBuiltin = [&](std::string_view type, UnionCase first, UnionCase second) {
        auto cases = std::vector { std::move(first), std::move(second) };
        for (auto& each: cases)
            if (!_names.contains(each.name))
                each.clearName = each.name;
        _unions.emplace(TypeRef { .module = std::string { BuiltinModule }, .name = std::string { type } },
                        std::move(cases));
    };
    addBuiltin("option",
               { .name = "None", .content = CaseContent::Nothing },
               { .name = "Some", .content = CaseContent::Value });
    addBuiltin("result",
               { .name = "Ok", .content = CaseContent::Value },
               { .name = "Error", .content = CaseContent::Value });
}

void UnionCases::add(Unions unions, std::string_view path)
{
    auto counts = std::map<std::string, std::size_t, std::less<>> {};
    for (auto const& cases: unions | std::views::values)
        for (auto const& each: cases)
            ++counts[each.name];
    for (auto& [type, cases]: unions)
    {
        for (auto& each: cases)
        {
            each.isShared = counts.at(each.name) > 1;
            each.clearName = each.isShared ? std::format("{}{}.{}", path, type.name, each.name)
                                           : std::format("{}{}{}", path, pathIn(type.name), each.name);
        }
        _unions.emplace(std::move(type), std::move(cases));
    }
    std::ranges::copy(counts | std::views::keys, std::inserter(_names, _names.end()));
}

std::span<UnionCase const> UnionCases::find(TypeRef const& type) const
{
    auto const found = _unions.find(type);
    return found == _unions.end() ? std::span<UnionCase const> {} : std::span { found->second };
}

} // namespace endo::frontend
