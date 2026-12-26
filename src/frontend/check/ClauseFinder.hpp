// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <set>
#include <span>

#include <frontend/syntax/Syntax.hpp>
#include <typedtree/Tree.hpp>

/// Finds the clauses of the source that the tree has no checks for. This is the only place that knows where
/// clauses can stand: `requires` and the like behind a definition, `invariant` in a loop, `assert`, `assume`
/// and the conditions of types as they are written.
///
/// A clause belongs to the innermost function around it, or else to `main`. Conditions in declarations of
/// types are not found: they matter where a value of the type is made. A `decreases` is not found either, as
/// the code does the same with and without it.
namespace endo::frontend
{

using ClauseKinds = std::set<typedtree::ClauseKind>;

/// The parts of a function or lambda.
struct FunctionParts
{
    std::span<syntax::Parameter const> parameters; ///< Its parameters.
    syntax::TypeExpr const* result = nullptr;      ///< The type of its result; null if not written.
    syntax::Clauses const* clauses = nullptr;      ///< What the types of a `fun` ask for; null if it is none.
    syntax::Binding const* definition = nullptr;   ///< The definition that it is all of; null if none.
    syntax::Expr const* body = nullptr;            ///< What it computes.
};

/// @param definition A definition.
/// @return The `fun` that is the whole right side of one without parameters, or null. Its node is a Lambda.
/// The
///         clauses of such a definition belong to that `fun`.
[[nodiscard]] syntax::Expr const* wholeLambda(syntax::Binding const& definition);

/// @param definition A definition.
/// @return The function with `_` that is the whole right side of one without parameters and clauses, as in
///         `let show = print _`, or null. Its node is a PlaceholderLambda.
[[nodiscard]] syntax::Expr const* wholePlaceholderLambda(syntax::Binding const& definition);

/// @return The parts of a `fun`.
/// @param definition The definition that it is all of; null if none.
[[nodiscard]] FunctionParts partsOf(syntax::Lambda const& function, syntax::Binding const* definition);

/// @return The parts of the function that a definition with parameters makes.
[[nodiscard]] FunctionParts partsOf(syntax::Binding const& definition);

/// @return The clauses that belong to a function, without those of functions inside it.
[[nodiscard]] ClauseKinds clausesOf(FunctionParts const& function);

/// @param statements The top level of a file.
/// @return The clauses that belong to no function.
[[nodiscard]] ClauseKinds clausesOfMain(std::span<syntax::StmtPtr const> statements);

/// @return All clauses in a definition, also those of functions inside it.
[[nodiscard]] ClauseKinds allClausesIn(syntax::Binding const& definition);

} // namespace endo::frontend
