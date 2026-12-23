// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <expected>
#include <span>
#include <vector>

#include <codegen/Lowering.hpp>

/// @file Loops.hpp
/// The parts of the loops of the source. A function puts them together as a loop of WebAssembly, and the body
/// of a sequence, which leaves a loop in the middle and comes back, as segments.
///
/// To add a kind of loop, add a row to the table in LoweringLoops.cpp.

namespace endo::codegen
{

/// A loop whose parts are being written.
struct LoopParts
{
    Lowering& lowering;                  ///< The function under construction.
    typedtree::Expr const& expr;         ///< The loop. Its last child is the body.
    std::span<LocalStorage const> state; ///< Where its state lives, as LoopRule::state lists it.
};

/// The parts of one kind of loop, in the order in which they run. A part that can be null may be missing.
struct LoopRule
{
    std::size_t kind; ///< Its position in typedtree::ExprKind.
    /// Lists what the loop keeps from one iteration to the next. The types of all of them have a default
    /// value.
    std::expected<std::vector<Representation>, CompileError> (*state)(Lowering&, typedtree::Expr const&);
    /// Evaluates what stands before the body, once. Can be null.
    Lowered (*evaluate)(LoopParts const&);
    /// Goes to the label if there is no iteration at all. Can be null.
    void (*begin)(LoopParts const&, Label end);
    /// Starts an iteration, which it counts, or goes to the label if there is none.
    Lowered (*enter)(LoopParts const&, Label end);
    /// Runs after the body: goes to the label if another iteration follows. Can be null if one always does.
    void (*advance)(LoopParts const&, Label start);
};

/// Finds the parts of a loop.
/// @param expr Any expression.
/// @return Its rule; null if it is no loop.
[[nodiscard]] LoopRule const* loopRuleOf(typedtree::Expr const& expr);

} // namespace endo::codegen
