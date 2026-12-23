// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <span>

#include <codegen/Lowering.hpp>
#include <typedtree/Tree.hpp>

/// @file Sequences.hpp
/// How sequences are made and traversed: see "Sequences" in runtime.wat.

namespace endo::codegen
{

/// The fields of `$frame` in runtime.wat. What the body of the sequence keeps follows them.
enum class FrameField : uint8_t
{
    Next,      ///< The function that goes on to the next element.
    Segment,   ///< Where it goes on.
    Element,   ///< The element it gave last.
    FirstSlot, ///< The first of the body's own.
};

/// Writes the function that goes through a sequence, and pushes a new frame for it.
/// @param start The function that starts a traversal, in which the captured locals are bound.
/// @param captures The locals that the body uses.
/// @param body The body of the `seq`.
/// @return Nothing, or why it cannot be compiled.
[[nodiscard]] Lowered pushNewFrame(Lowering& start,
                                   std::span<typedtree::LocalId const> captures,
                                   typedtree::ExprId body);

/// Replaces the sequence on the stack with the frame of a new traversal, a `(ref $frame)`.
/// @param lowering The function under construction.
void startTraversal(Lowering& lowering);

/// Goes on to the next element: replaces the frame in @p frame with the one that holds the element, or with
/// null if there is none.
/// @param lowering The function under construction.
/// @param frame Holds the frame, a `(ref null $frame)`.
void advanceTraversal(Lowering& lowering, LocalStorage const& frame);

/// Pushes the element of a frame, in generic form.
/// @param lowering The function under construction.
/// @param frame Holds the frame.
void pushElement(Lowering& lowering, LocalStorage const& frame);

/// How a frame looks that a loop or a `yieldAll` keeps: `(ref null $frame)`.
/// @param module The module under construction.
/// @return The representation.
[[nodiscard]] Representation frameRepresentation(ModuleContext& module);

} // namespace endo::codegen
