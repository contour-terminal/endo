// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <concepts>
#include <string_view>
#include <variant>

#include <frontend/check/Inference.hpp>
#include <frontend/syntax/Syntax.hpp>

namespace endo::frontend
{

/// Tells what the program still has from a new value, such as the result of a call.
/// @param file The file of the expression.
/// @param expr An expression.
/// @param isProperty Whether a target is a property, which makes a new value each time.
/// @return The name in the expression, if it only names a value, or a field or element of one, so that the
///         value is still there afterwards; null otherwise.
[[nodiscard]] syntax::Expr const* keptName(TypedFile const& file,
                                           syntax::Expr const& expr,
                                           std::predicate<Target const&> auto const& isProperty)
{
    auto const* source = &expr;
    while (true)
    {
        auto const target = file.resolved.targets.find(source->id);
        auto const hasTarget = target != file.resolved.targets.end();
        if ((hasTarget && isProperty(target->second)) || file.members.contains(source->id))
            return nullptr;
        if (auto const* const paren = std::get_if<syntax::Paren>(&source->node))
            source = paren->inner.get();
        else if (auto const* const index = std::get_if<syntax::Index>(&source->node))
            source = index->base.get();
        else if (auto const* const field = std::get_if<syntax::Field>(&source->node);
                 field != nullptr && !hasTarget)
            source = field->base.get();
        else // `M.x` is a name too.
            return field != nullptr || std::holds_alternative<syntax::Name>(source->node)
                           || std::holds_alternative<syntax::Placeholder>(source->node)
                       ? source
                       : nullptr;
    }
}

/// @return Whether keptName() finds a name.
[[nodiscard]] bool isKept(TypedFile const& file,
                          syntax::Expr const& expr,
                          std::predicate<Target const&> auto const& isProperty)
{
    return keptName(file, expr, isProperty) != nullptr;
}

/// The built-in functions whose result holds what is in their argument.
inline constexpr auto PassingFunctions = std::to_array<std::string_view>({ "force", "ref" });

/// @return Whether a built-in function is one of PassingFunctions.
[[nodiscard]] inline bool handsOut(BuiltinRef const& function)
{
    return std::ranges::contains(PassingFunctions, function.name);
}

/// Like keptName(), but looks also through `force` and `ref`: what `force l` gives is still in `l`.
/// @return The name through which the program still has the value of the expression afterwards, or null.
[[nodiscard]] syntax::Expr const* keptNameInside(TypedFile const& file,
                                                 syntax::Expr const& expr,
                                                 std::predicate<Target const&> auto const& isProperty)
{
    auto const passesOn = [&](syntax::Expr const& function) {
        auto const target = file.resolved.targets.find(function.id);
        if (target == file.resolved.targets.end())
            return false;
        auto const* const builtin = std::get_if<BuiltinRef>(&target->second);
        return builtin != nullptr && handsOut(*builtin);
    };
    auto const* source = &expr;
    while (true)
    {
        if (auto const* const name = keptName(file, *source, isProperty))
            return name;
        auto const isWhole =
            !file.resolved.targets.contains(source->id) && !file.members.contains(source->id);
        if (auto const* const paren = std::get_if<syntax::Paren>(&source->node))
            source = paren->inner.get();
        else if (auto const* const index = std::get_if<syntax::Index>(&source->node))
            source = index->base.get();
        else if (auto const* const field = std::get_if<syntax::Field>(&source->node);
                 field != nullptr && isWhole)
            source = field->base.get();
        else if (auto const* const call = std::get_if<syntax::Call>(&source->node);
                 call != nullptr && call->arguments.size() == 1 && passesOn(*call->callee))
            source = call->arguments.front().get();
        else if (auto const* const pipe = std::get_if<syntax::Binary>(&source->node);
                 pipe != nullptr && pipe->op == syntax::BinaryOp::Pipe && passesOn(*pipe->right))
            source = pipe->left.get();
        else
            return nullptr;
    }
}

} // namespace endo::frontend
