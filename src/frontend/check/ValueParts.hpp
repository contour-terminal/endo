// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <set>
#include <vector>

#include <frontend/check/Inference.hpp>
#include <frontend/check/Target.hpp>
#include <frontend/syntax/Syntax.hpp>

/// Which parts of an expression its value is made of.
namespace endo::frontend
{

/// What is assumed about the value that a function gives.
enum class CallResult : uint8_t
{
    New,           ///< It is another value than the arguments. Only a case holds what it is given.
    MayBeArgument, ///< It can be one of them, or hold one.
};

/// @param function What is called.
/// @return The case that it makes a value of, such as `Some`; null if it is none.
[[nodiscard]] CaseRef const* caseOf(TypedFile const& file, syntax::Expr const& function);

/// @return What a call gives to a function, also behind a dot, in a pipe, or in a function that has some of
/// its
///         arguments already.
[[nodiscard]] std::vector<syntax::Expr const*> argumentsOf(TypedFile const& file, syntax::Expr const& call);

/// @param file The file of the expression.
/// @param expr An expression.
/// @param result What a call in it can give.
/// @return The expressions inside of it that can give its value or a part of it. For a comprehension, these
/// are
///         what it runs over, without its body.
[[nodiscard]] std::vector<syntax::Expr const*> valuesIn(TypedFile const& file,
                                                        syntax::Expr const& expr,
                                                        CallResult result);

/// @return The locals of the source that a value is built from, if the expression does nothing but build it:
/// from
///         names, their fields, literals and cases. Nothing if it does more, such as a call or a choice; it
///         could then end without giving them.
[[nodiscard]] std::optional<std::set<typedtree::LocalId>> namesBuiltInto(TypedFile const& file,
                                                                         syntax::Expr const& expr);

} // namespace endo::frontend
