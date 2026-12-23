// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <type_traits>
#include <variant>

#include <frontend/check/TypeConditions.hpp>

namespace endo::frontend
{

bool hasCondition(syntax::TypeExpr const& type)
{
    if (std::holds_alternative<syntax::ConditionedType>(type.node))
        return true;
    auto found = false;
    syntax::forEachChild(type, [&](auto const& child) {
        if constexpr (std::is_same_v<std::remove_cvref_t<decltype(child)>, syntax::TypeExpr>)
            found = found || hasCondition(child);
    });
    return found;
}

TypeConditions conditionsOf(syntax::TypeDecl const& declaration)
{
    auto const isConditioned = [](syntax::FieldDecl const& field) {
        return hasCondition(*field.type);
    };
    auto result = TypeConditions {};
    if (declaration.condition)
        result.emplace();
    if (auto const* const record = std::get_if<syntax::RecordDecl>(&declaration.definition);
        record != nullptr && std::ranges::any_of(record->fields, isConditioned))
        result.emplace();
    if (auto const* const choice = std::get_if<syntax::UnionDecl>(&declaration.definition))
        for (auto const& each: choice->cases)
            if (std::ranges::any_of(each.parts, isConditioned))
                result.insert(each.name.name);
    return result;
}

} // namespace endo::frontend
