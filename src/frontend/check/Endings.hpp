// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/FileEffects.hpp>
#include <frontend/check/Inference.hpp>
#include <frontend/check/Modules.hpp>
#include <frontend/check/Reports.hpp>
#include <frontend/syntax/Syntax.hpp>

/// @file Endings.hpp
/// What is known about whether the functions and loops of a file end.

namespace endo::frontend
{

/// Finds out which recursion and which loops end.
///
/// A function ends if each call of itself gets only a part of what it was given. A number that is counted up
/// or down, and a written `decreases`, wait for a proof. Functions that call each other in a circle all get
/// the same answer: there, one parameter of each has to get smaller on every way round, or each has a
/// `decreases`. Calls in the body of a `seq` do not count, since whoever asks for its elements runs
/// them.
/// @param file The file.
/// @param catalogue The built-in functions.
/// @param imported The modules that the file imports.
/// @param reports Receives an error for each `decreases` that names nothing which changes, and nothing else.
/// @return What repeats in the file.
[[nodiscard]] Endings findEndings(TypedFile const& file,
                                  Catalogue const& catalogue,
                                  ModuleExports const& imported,
                                  Reports& reports);

} // namespace endo::frontend
