// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string>
#include <string_view>

#include <frontend/check/Inference.hpp>

/// @file Signatures.hpp
/// Writes down what a module offers, in the language of Natives.endoi, so that people and programs can judge
/// it without its code.

namespace endo::frontend
{

/// The first line of every file that `endo check --signatures` writes. It tells them from those of other
/// origin.
inline constexpr auto SignatureHeader =
    std::string_view { "# Written by 'endo check --signatures'. Do not edit." };

/// @param text The text of a `.endoi`.
/// @return Whether `endo check --signatures` has written it.
[[nodiscard]] bool hasSignatureHeader(std::string_view text);

/// Writes the types of a module, and then its functions, values and properties, each in the order of the
/// source and with the `///` lines above it. What the language of these files cannot say yet, such as a
/// `requires`, stands in comments. What is private is left out. The same file always gives the same text.
/// Whether a function gives something new or keeps an argument is not written yet: `gives new` and `keeps`.
///
/// Of the rest, it never says less than the module does. A condition that it cannot name, a `let mut`, what a
/// property can, and an ending that waits for a proof have a comment. Effects that are not known are written
/// as `process, state`, with a comment that says so.
/// @param file A module without errors, with its effects.
/// @param imported The modules that it imports.
/// @param source Its text.
/// @return The text of the `.endoi`, with line feeds only and one at its end.
[[nodiscard]] std::string signaturesOf(TypedFile const& file,
                                       ModuleExports const& imported,
                                       std::string_view source);

} // namespace endo::frontend
