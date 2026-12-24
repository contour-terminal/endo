// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/FileEffects.hpp>
#include <frontend/check/Inference.hpp>
#include <frontend/check/Modules.hpp>
#include <frontend/check/Ownership.hpp>

/// @file EffectInference.hpp
/// Finds out what the functions of a file do besides giving a result. It works on the finished types.

namespace endo::frontend
{

/// What the name of an effect that does not exist means in a `uses`.
enum class UnknownNames : uint8_t
{
    Refused,   ///< It is an error, so the file does not run.
    AnyEffect, ///< The file runs all the same, so any effect can have been meant.
};

/// Finds out the effects in a file.
/// @param file The file, which has no errors in its types. Where it has some, effects can be missing.
/// @param ownership Who finishes which value in it.
/// @param endings Which of its functions and loops end.
/// @param catalogue The built-in functions.
/// @param imported The modules that it imports.
/// @param names What the name of an effect that does not exist means in this file.
/// @return The effects.
[[nodiscard]] EffectsOfFile inferEffects(TypedFile const& file,
                                         Ownership const& ownership,
                                         Endings const& endings,
                                         Catalogue const& catalogue,
                                         ModuleExports const& imported,
                                         UnknownNames names = UnknownNames::Refused);

} // namespace endo::frontend
