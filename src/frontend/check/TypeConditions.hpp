// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <functional>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/syntax/Syntax.hpp>
#include <typedtree/Tree.hpp>

/// @file TypeConditions.hpp
/// Finds out which values have to fulfil a condition that is written in a type.

namespace endo::frontend
{

/// Which values of a declared type have to fulfil a condition: those of each case with such a name, and all
/// of them if there is an empty name.
using TypeConditions = std::set<std::string, std::less<>>;

/// What the parameters of a type stand for.
enum class ParameterKind : uint8_t
{
    Type,  ///< A type, as `'a`.
    Value, ///< A value, as `'n: i64`.
};

/// The types whose condition depends on values, by their names without the modules in front, and what their
/// parameters stand for.
using ValueTypes = std::map<std::string, std::vector<ParameterKind>, std::less<>>;

/// Finds a type of an earlier command.
/// @param name The name as it is written.
/// @return What its parameters stand for; empty if there is no such type, or if it has none.
using FindParameters = std::function<std::vector<ParameterKind>(std::string_view name)>;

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
///   condition, together with those of the elements if the type is a list. In the declaration, `true` stands
///   instead.
/// - The condition in the type of a parameter becomes a `requires` of the function, and that in the type of
/// its
///   result an `ensures`.
/// - That in the type of a value becomes an `ensures` of its definition. If it is a `let mut`, whatever is
///   assigned to it has to fulfil this too.
///
/// - That in the type of the elements of a list, as in `list<(i64 where self > 0)>`, becomes one of the list,
///   which calls `forall`. Of what an `option` or a `result` holds, a `match` looks at it, and of a tuple
///   each position.
///
/// A type can depend on values, as `type Vec<'a, 'n: i64> = list<'a> where length self == 'n`. Its function
/// has one more parameter for each value. For each value for which the condition has an equation, there is
/// another function, see typedtree::conditionName(), that computes it, as `length self`. Where such a type is
/// written, as in `Vec<i64, 3>`, a ValueFulfils stands for its condition, at all of the places above.
///
/// Conditions at other places, such as in the type of the content of a `seq`, stay as they are. So do
/// those in a file that declares a type `list` or a case `Some` of its own. Those of a `let mut` at the top
/// level do so in a file that others can use, as they could assign to it.
/// @param file The file.
/// @param kind What kind of file it is.
/// @param imported The types of other files whose condition depends on values. Those of the file are added.
/// @param earlier Finds the types of earlier commands.
void liftConditions(syntax::File& file,
                    typedtree::FileKind kind,
                    ValueTypes imported = {},
                    FindParameters const& earlier = {});

} // namespace endo::frontend
