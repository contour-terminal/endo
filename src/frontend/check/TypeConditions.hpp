// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <functional>
#include <set>
#include <string>
#include <string_view>

#include <frontend/syntax/Syntax.hpp>

/// @file TypeConditions.hpp
/// Finds out which values have to fulfil a condition that is written in a type.

namespace endo::frontend
{

/// Which values of a declared type have to fulfil a condition: those of each case with such a name, and all
/// of them if there is an empty name.
using TypeConditions = std::set<std::string, std::less<>>;

/// @return Whether a condition is written somewhere in a type, at the top or as a part of it.
[[nodiscard]] bool hasCondition(syntax::TypeExpr const& type);

/// @param declaration The declaration of a type.
/// @return Its conditions for which there is no function, see liftConditions().
[[nodiscard]] TypeConditions conditionsOf(syntax::TypeDecl const& declaration);

/// @return Whether there is a function for the condition of a type, see liftConditions().
[[nodiscard]] bool isLifted(syntax::TypeDecl const& declaration);

/// Turns conditions in types into what is checked like the rest of a program:
///
/// - Behind `type Port = i64 where self > 0`, there is a function, see typedtree::conditionName(), that takes
/// a `Port`, called `self`, and gives the
///   condition. In the declaration, `true` stands instead.
/// - The condition in the type of a parameter becomes a `requires` of the function, and that in the type of
/// its
///   result an `ensures`.
///
/// Conditions at other places, such as in the type of a field or of a list, stay as they are.
void liftConditions(syntax::File& file);

} // namespace endo::frontend
