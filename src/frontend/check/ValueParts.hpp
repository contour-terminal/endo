// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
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
[[nodiscard]] std::vector<syntax::Expr const*> givenIn(TypedFile const& file, syntax::Expr const& call);

/// @param file The file of the expression.
/// @param expr An expression.
/// @param result What a call in it can give.
/// @return The expressions inside of it that can give its value or a part of it. For a comprehension, these
/// are
///         what it runs over, without its body.
[[nodiscard]] std::vector<syntax::Expr const*> valuesIn(TypedFile const& file,
                                                        syntax::Expr const& expr,
                                                        CallResult result);

/// @return What is called by a call, by a pipe, or behind a dot; null if the expression is none of these.
[[nodiscard]] syntax::Expr const* calleeOf(TypedFile const& file, syntax::Expr const& expr);

/// @return The function that an expression names, without the arguments that it has already.
[[nodiscard]] syntax::Expr const& functionIn(syntax::Expr const& expr);

/// @param expr A name, or fields and elements of one.
/// @return The local that the name is; null if the expression is anything else.
[[nodiscard]] LocalRef const* rootLocalOf(TypedFile const& file, syntax::Expr const& expr);

} // namespace endo::frontend
