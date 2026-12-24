// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/check/EffectPlaces.hpp>
#include <frontend/check/FileEffects.hpp>
#include <typedtree/Effects.hpp>

/// @file EffectMessages.hpp
/// What is said about effects.

namespace endo::frontend
{

/// Effects that have one cause.
struct EffectReason
{
    typedtree::EffectSet effects; ///< The effects.
    EffectCause cause;            ///< Their cause; its `effect` is one of them.

    /// @return Whether something in the body itself repeats, and may do so for ever.
    [[nodiscard]] bool isEndless() const noexcept
    {
        return cause.kind == CauseKind::Loop || cause.kind == CauseKind::Recursion;
    }
};

/// @param causes See BodyEffects::causes.
/// @param effects Those that matter.
/// @return The causes of these effects, in the order of their places, each one once.
[[nodiscard]] std::vector<EffectReason> reasonsFor(std::span<EffectCause const> causes,
                                                   typedtree::EffectSet effects);

/// @return Effects in a sentence: `net, env and clock`.
[[nodiscard]] std::string inWords(typedtree::EffectSet effects);

/// @return `it calls 'fetch' in line 7`
[[nodiscard]] std::string toString(EffectCause const& cause);

/// @param who Who has the effects, as in `'load'`.
/// @return `'load' uses net, since it calls 'fetch' in line 7`, or that it may never finish.
[[nodiscard]] std::string messageOf(std::string_view who, EffectReason const& reason);

/// Tells more about a message with several causes, or with one in another function of the file.
/// @param reasons All causes. The first one is in the message.
/// @param effects The effects of the file.
/// @param places Knows the names of its functions.
/// @return Only a few notes.
[[nodiscard]] std::vector<Diagnostic> notesFor(std::span<EffectReason const> reasons,
                                               EffectsOfFile const& effects,
                                               EffectPlaces const& places);

} // namespace endo::frontend
