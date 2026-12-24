// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/FileEffects.hpp>
#include <frontend/check/Inference.hpp>
#include <frontend/check/Modules.hpp>
#include <frontend/check/Ownership.hpp>

/// @file EffectInference.hpp
/// Finds out what the functions of a file do besides giving a result. It works on the finished types.

namespace endo::frontend
{

/// Finds out the effects in a file.
/// @param file The file, which has no errors in its types. Where it has some, effects can be missing.
/// @param ownership Who finishes which value in it.
/// @param endings Which of its functions and loops end.
/// @param catalogue The built-in functions.
/// @param imported The modules that it imports.
/// @return The effects.
[[nodiscard]] EffectsOfFile inferEffects(TypedFile const& file,
                                         Ownership const& ownership,
                                         Endings const& endings,
                                         Catalogue const& catalogue,
                                         ModuleExports const& imported);

} // namespace endo::frontend
