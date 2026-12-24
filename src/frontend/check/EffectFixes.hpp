// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/check/EffectPlaces.hpp>
#include <frontend/syntax/Syntax.hpp>
#include <typedtree/Effects.hpp>

/// @file EffectFixes.hpp
/// Writes `uses` where one is missing or wrong. The text of what is right stays as it is.

namespace endo::frontend
{

/// What happens to an effect that is declared and that nothing uses.
enum class IdleEffects : uint8_t
{
    Kept,    ///< It stays: an exported function may promise more than it needs today.
    Removed, ///< It goes.
};

/// A `uses` as it has to be.
struct CorrectedUses
{
    std::string text;          ///< The whole of it: `uses net, fs.write`, or `uses none`.
    std::vector<TextEdit> fix; ///< What changes the source to it; empty if it is right.
};

/// Corrects a `uses` that is written. Names of no effect go, new ones stand at the end.
/// @param written The `uses`.
/// @param needed The effects that there are.
[[nodiscard]] CorrectedUses correctedList(syntax::EffectList const& written,
                                          typedtree::EffectSet needed,
                                          IdleEffects idle);

/// Corrects what a function declares.
/// @param comments All comments of the file.
[[nodiscard]] CorrectedUses correctedFunction(EffectDefinition const& function,
                                              typedtree::EffectSet needed,
                                              IdleEffects idle,
                                              std::span<syntax::Comment const> comments);

/// Corrects what the top-level code of a file declares. A new line stands in front of the first statement and
/// of a comment that belongs to it, but behind a `#!` and behind directives such as `# expect: 1`.
[[nodiscard]] CorrectedUses correctedFile(syntax::File const& file, typedtree::EffectSet needed);

/// Adds effects to a function type.
/// @param range Where the type stands.
/// @param needed The effects.
[[nodiscard]] std::vector<TextEdit> correctedType(WrittenFunctionType const& type,
                                                  SourceRange const& range,
                                                  typedtree::EffectSet needed);

/// @param type A function type.
/// @param effects What it has instead of its own effects.
/// @return It as it is written; nothing if a value or a condition is in it.
[[nodiscard]] std::optional<std::string> textOf(syntax::FunctionType const& type,
                                                typedtree::EffectSet effects);

/// @param text Goes in front of a place.
/// @param range The place starts it.
[[nodiscard]] TextEdit insertedBefore(SourceRange const& range, std::string text);

/// @param text Goes behind a place.
/// @param range The place ends it.
[[nodiscard]] TextEdit insertedBehind(SourceRange const& range, std::string text);

} // namespace endo::frontend
