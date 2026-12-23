// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <format>
#include <variant>

#include <frontend/check/Lowerer.hpp>

/// Bare values at the prompt, which no file has.
namespace endo::frontend
{

using typedtree::Primitive;

namespace
{
    template <typename Kind>
    [[nodiscard]] bool isKind(typedtree::Type const& type)
    {
        return std::holds_alternative<Kind>(type);
    }

    template <Primitive Which>
    [[nodiscard]] bool isPrimitive(typedtree::Type const& type)
    {
        auto const* const known = std::get_if<typedtree::PrimitiveType>(&type);
        return known != nullptr && known->primitive == Which;
    }

    /// A form with the types that have it.
    struct BareFormRow
    {
        BareForm form {};
        bool (*isOfForm)(typedtree::Type const&);
    };

    /// All other types are BareForm::Other.
    constexpr auto BareForms = std::to_array<BareFormRow>({
        { .form = BareForm::Unit, .isOfForm = &isPrimitive<Primitive::Unit> },
        { .form = BareForm::Truth, .isOfForm = &isPrimitive<Primitive::Bool> },
        { .form = BareForm::Result, .isOfForm = &isKind<typedtree::ResultType> },
        { .form = BareForm::Function, .isOfForm = &isKind<typedtree::FunctionType> },
    });
} // namespace

BareForm bareFormOf(typedtree::Type const& type)
{
    auto const* const row =
        std::ranges::find_if(BareForms, [&](BareFormRow const& each) { return each.isOfForm(type); });
    return row == BareForms.end() ? BareForm::Other : row->form;
}

std::string missingArgumentMessage(syntax::Expr const& value, std::string_view type)
{
    auto const* const name = std::get_if<syntax::Name>(&value.node);
    return std::format("{} needs an argument: {}",
                       name == nullptr ? std::string { "this function" } : std::format("'{}'", name->name),
                       type);
}

ExprId Lowerer::failure(SourceRange range)
{
    auto const wrapped = resultWithError(_unit);
    auto const code = add(typedtree::IntExpr { "1" }, primitive(Primitive::I64), range);
    // Without a message nothing is said, as after `false` in every shell.
    auto const message = add(typedtree::StringExpr {}, primitive(Primitive::Str), range);
    auto const error = add(typedtree::RecordExpr { { "code", "message" } },
                           *contentOf(wrapped, WrappedCase::Other),
                           range,
                           { code, message });
    auto const leaving = add(typedtree::CaseExpr { "Error" }, wrapped, range, { error });
    return add(typedtree::ExitWithExpr {}, _unit, range, { leaving });
}

ExprId Lowerer::shown(ExprId value, SourceRange range)
{
    return callBuiltin("Prompt.show", { _tree.expr(value).type }, { value }, _unit, range, Position::Inner);
}

ExprId Lowerer::shownOrFailed(ExprId value, SourceRange range)
{
    auto const content = valueOrExit(value, range);
    return _tree.expr(content).type == _unit ? content : shown(content, range);
}

ExprId Lowerer::decidingOrShown(ExprId value, SourceRange range)
{
    if (_part->deciding == syntax::Deciding::No)
        return shown(value, range);
    auto const nothing = unitAt(range);
    return add(typedtree::IfExpr {}, _unit, range, { value, nothing, failure(range) });
}

void Lowerer::lowerBareValue(syntax::Expr const& expr)
{
    if (_part->role == syntax::PartRole::Truth)
    {
        auto const* const word = std::get_if<syntax::BoolLit>(&expr.node);
        if (word == nullptr || !word->value)
            _main.push_back(failure(expr.range));
        return;
    }

    /// What becomes of the values of a form.
    struct EffectRow
    {
        BareForm form {};
        ExprId (Lowerer::*effect)(ExprId, SourceRange) = nullptr; ///< Null: the value is all there is.
    };

    // A function has been reported.
    constexpr auto Effects = std::to_array<EffectRow>({
        { .form = BareForm::Unit, .effect = nullptr },
        { .form = BareForm::Result, .effect = &Lowerer::shownOrFailed },
        { .form = BareForm::Truth, .effect = &Lowerer::decidingOrShown },
        { .form = BareForm::Function, .effect = &Lowerer::shown },
        { .form = BareForm::Other, .effect = &Lowerer::shown },
    });
    auto value = lower(expr);
    // A command that ends in a function: if it fails, its code counts, and otherwise the value is a bare one.
    if (auto const command = _file.commands.find(expr.id);
        command != _file.commands.end() && command->second == CommandPlace::Value)
        value = valueOrExit(value, expr.range);
    auto const form = bareFormOf(_tree.types()[_tree.expr(value).type]);
    auto const* const row = std::ranges::find(Effects, form, &EffectRow::form);
    _main.push_back(row->effect == nullptr ? value : (this->*row->effect)(value, expr.range));
}

} // namespace endo::frontend
