// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <functional>
#include <set>
#include <string>

#include <frontend/syntax/Syntax.hpp>

/// Conditions in declarations of types. Nothing checks them yet, so the tree says where a value is made that
/// may break one.
namespace endo::frontend
{

/// The parts of a type that have a condition: the names of cases, and an empty name if all its values have to
/// fulfil one.
using TypeConditions = std::set<std::string, std::less<>>;

/// @return Whether a type has a `where`, also inside of it.
[[nodiscard]] bool hasCondition(syntax::TypeExpr const& type);

/// @param declaration The declaration of a type.
/// @return Which of its values have to fulfil a condition that stands in the declaration.
[[nodiscard]] TypeConditions conditionsOf(syntax::TypeDecl const& declaration);

} // namespace endo::frontend
