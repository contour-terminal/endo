// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <span>
#include <stdexcept>

#include <codegen/Lowering.hpp>

/// @file Counted.hpp
/// Code for values in linear memory with a count of their users; see
/// docs/superpowers/plans/2026-12-26-ownership-stage-e.md. It replaces the rules for the nodes that make,
/// read or release such values. All others, such as those for numbers, are the same for both kinds of memory.
///
/// Each function owns its arguments and gives its result away. A value that leaves a local goes on without a
/// change of its count, and one that stays there as well gets another user: see LastUses.hpp.

namespace endo::codegen
{

/// The code of a program needs something that is not supported with counted values yet. It is thrown, since
/// the places that notice it are deep in code that cannot fail otherwise; compileCounted() turns it into an
/// error.
class NotCountedYet: public std::runtime_error
{
  public:
    using std::runtime_error::runtime_error;
};

/// @return The rules that replace those for collected values. One without a function refuses the node.
[[nodiscard]] std::span<LoweringRule const> countedRules() noexcept;

/// Releases what a path of a function does not use, at its start.
/// @param lowering The function under construction.
/// @param path The first expression of the path.
void releaseAtStart(Lowering& lowering, typedtree::ExprId path);

/// Releases what LastUses::atEnd says of an expression, whose value is on the stack.
void releaseAtEnd(Lowering& lowering, typedtree::ExprId expr);

} // namespace endo::codegen
