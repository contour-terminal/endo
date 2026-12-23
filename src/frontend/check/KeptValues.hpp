// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <concepts>
#include <variant>

#include <frontend/check/Inference.hpp>
#include <frontend/syntax/Syntax.hpp>

namespace endo::frontend
{

/// Tells what the program still has from a new value, such as the result of a call.
/// @param file The file of the expression.
/// @param expr An expression.
/// @param isProperty Whether a target is a property, which makes a new value each time.
/// @return Whether the expression only names a value, or a field or element of one, so that the value is
/// still
///         there afterwards.
[[nodiscard]] bool isKept(TypedFile const& file,
                          syntax::Expr const& expr,
                          std::predicate<Target const&> auto const& isProperty)
{
    auto const* source = &expr;
    while (true)
    {
        auto const target = file.resolved.targets.find(source->id);
        auto const hasTarget = target != file.resolved.targets.end();
        if ((hasTarget && isProperty(target->second)) || file.members.contains(source->id))
            return false;
        if (auto const* const paren = std::get_if<syntax::Paren>(&source->node))
            source = paren->inner.get();
        else if (auto const* const index = std::get_if<syntax::Index>(&source->node))
            source = index->base.get();
        else if (auto const* const field = std::get_if<syntax::Field>(&source->node);
                 field != nullptr && !hasTarget)
            source = field->base.get();
        else // `M.x` is a name too.
            return field != nullptr || std::holds_alternative<syntax::Name>(source->node)
                   || std::holds_alternative<syntax::Placeholder>(source->node);
    }
}

} // namespace endo::frontend
