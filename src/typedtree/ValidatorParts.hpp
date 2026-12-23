// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <typedtree/ValidatorFacts.hpp>

/// @file ValidatorParts.hpp
/// The parts that validate() is made of. Not part of the interface of the library.

namespace endo::typedtree::validation
{

/// Lists the types that an expression mentions: its own, type arguments, parameters and what it catches.
/// @param expr The expression.
/// @return The types, its own first.
[[nodiscard]] std::vector<TypeId> typesMentionedBy(Expr const& expr);

/// @param kinds A list of unchecked clauses, in any order.
/// @return Whether a kind occurs twice in it.
[[nodiscard]] bool repeatsAClause(std::span<ClauseKind const> kinds);

/// Checks what the other parts rely on: that all ids exist, that numbers of children are right, and that no
/// node has two parents. The other parts must not run on a tree that has such errors.
/// @param tree The tree to check.
/// @return The errors found.
[[nodiscard]] std::vector<ValidationError> checkStructure(Tree const& tree);

/// Checks the declarations: types, `uses`, the outside of functions and values, and the clauses of `main`.
/// @param facts The tree, and where errors go.
void checkDeclarations(Facts& facts);

/// Checks an expression against the types of its children: everything that does not depend on where it
/// stands.
/// @param facts The tree, and where errors go.
/// @param id The expression.
/// @param generics The generics that type variables in it stand for.
void checkNode(Facts& facts, ExprId id, std::span<Generic const> generics);

/// A local that a pattern binds.
struct PatternLocal
{
    LocalId local {}; ///< The local.
    TypeId type {};   ///< Its type.
};

/// Checks a pattern and everything in it.
/// @param facts The tree, and where errors go.
/// @param id The pattern.
/// @param matched The type of the value it is matched with.
/// @param generics The generics that type variables in it stand for.
/// @param where The expression that has the arm.
/// @return The locals it binds, in the order of the text form.
[[nodiscard]] std::vector<PatternLocal> checkPattern(
    Facts& facts, PatternId id, TypeId matched, std::span<Generic const> generics, ExprId where);

/// Checks that the types an expression or pattern mentions are declared, and their variables too.
/// @param facts The tree, and where errors go.
/// @param type The type.
/// @param name What mentions it, for the message.
/// @param generics The generics that type variables in it stand for.
/// @param where The expression.
void checkMentionedType(
    Facts& facts, TypeId type, std::string_view name, std::span<Generic const> generics, ExprId where);

/// Checks everything that depends on where an expression stands: scopes, captures, early exits, tail calls
/// and the order of references. Calls checkNode() and checkPattern() for all functions and `main`.
/// @param facts The tree, and where errors go.
void checkBodies(Facts& facts);

} // namespace endo::typedtree::validation
