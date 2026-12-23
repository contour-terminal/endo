// SPDX-License-Identifier: Apache-2.0
#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <frontend/catalogue/ShellProperties.hpp>
#include <frontend/check/Lowerer.hpp>
#include <frontend/syntax/Table.hpp>

/// What only the prompt and its files have.
namespace endo::frontend
{

using typedtree::ExprId;

namespace
{
    /// How the properties of one form are set.
    struct SetterRow
    {
        PropertyForm form;         ///< The form.
        std::string_view function; ///< The built-in that sets them.
        bool isGeneric;            ///< Whether it takes values of every type.
    };

    constexpr auto Setters = std::to_array<SetterRow>({
        { .form = PropertyForm::Plain, .function = "Prompt.set", .isGeneric = true },
        { .form = PropertyForm::Function, .function = "Prompt.setFunction", .isGeneric = false },
    });

    constexpr auto Getter = std::string_view { "Prompt.get" };
} // namespace

ExprId Lowerer::property(ShellProperty const& property,
                         TypeId type,
                         std::optional<ExprId> value,
                         SourceRange range)
{
    auto const name = add(
        typedtree::StringExpr { std::string { property.name } }, primitive(typedtree::Primitive::Str), range);
    if (!value)
        return callBuiltin(Getter, { type }, { name }, type, range, Position::Inner);
    auto const* const setter = syntax::findRow(Setters, property.form, &SetterRow::form);
    if (setter == nullptr)
        return unitAt(range); // The resolver has reported the assignment.
    auto typeArguments = setter->isGeneric ? std::vector { type } : std::vector<TypeId> {};
    return callBuiltin(
        setter->function, std::move(typeArguments), { name, *value }, _unit, range, Position::Inner);
}

} // namespace endo::frontend
