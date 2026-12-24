// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/check/FileEffects.hpp>
#include <frontend/syntax/Syntax.hpp>
#include <typedtree/Effects.hpp>
#include <typedtree/Tree.hpp>

namespace endo::frontend
{

/// Why something waits for a proof.
enum class WaitingKind : uint8_t
{
    Clause, ///< A condition that is only read so far.
    Ending, ///< Something that repeats and has a measure, which only a proof can confirm.
};

/// Something that a proof has to show, or that is only read so far.
struct Waiting
{
    WaitingKind kind {}; ///< Why it waits.
    /// The word of a clause, as `requires` or `where`, `assert` or `assume`; `loop` or `recursion`.
    std::string word;
    std::string name;  ///< For a recursion the function; else empty.
    SourceRange range; ///< The place; for a `where` that of its condition, for a recursion that of the name.
    std::optional<SourceRange> measure = std::nullopt; ///< For something that repeats, its `decreases`.

    bool operator==(Waiting const&) const = default;
};

/// Something that has no form in the tree yet, so that the file has no tree.
struct NotSupported
{
    std::string what;  ///< What it is; starts with NotLoweredPrefix.
    SourceRange range; ///< Its first place in the file.

    bool operator==(NotSupported const&) const = default;
};

/// How it is known that something has an effect.
enum class EffectOrigin : uint8_t
{
    Declared, ///< A `uses` names it.
    Found,    ///< The code does it.
};

/// A place where a file has an effect.
struct EffectUse
{
    SourceRange range;           ///< The `uses`, or what has the effect, such as a call.
    typedtree::Effect effect {}; ///< The effect.
    EffectOrigin origin {};      ///< How it is known.

    auto operator<=>(EffectUse const&) const = default;
};

/// Lists every clause except `uses`, and every `where`, `assert` and `assume` of a file.
/// @param file The file. It can have errors.
/// @return The places in their order.
[[nodiscard]] std::vector<Waiting> findClauses(syntax::File const& file);

/// Lists all that waits for a proof if it is known what ends: every clause except `uses` and `decreases`, and
/// each loop and function whose measure nobody has confirmed. A `decreases` belongs to one of these.
/// @param file The file.
/// @param kind What kind of file it is.
/// @param endings What ends in it.
/// @return The places in their order.
[[nodiscard]] std::vector<Waiting> findWaiting(syntax::File const& file,
                                               typedtree::FileKind kind,
                                               Endings const& endings);

/// Lists where a file declares or has one of the effects that set no limit: `process`, which may do anything,
/// and `diverge`, which may never finish.
/// @param file The file.
/// @param kind What kind of file it is.
/// @param effects Its effects. Without them, only what it declares is found.
/// @return The places in their order.
[[nodiscard]] std::vector<EffectUse> findUnlimitedEffects(syntax::File const& file,
                                                          typedtree::FileKind kind,
                                                          std::optional<EffectsOfFile> const& effects);

/// @param file The file. It can have errors.
/// @return Every `let manual` with all that belongs to it, in their order.
[[nodiscard]] std::vector<SourceRange> findManualResources(syntax::File const& file);

} // namespace endo::frontend
