// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

/// What each word of a program is, for a web page that shows it in colours: the same as an editor gets from
/// the language server.
namespace endo::playground
{

/// A part of a program, as five numbers: its line and where it starts in there, both counted from 0; its
/// length; its ide::SemanticKind, and its ide::SemanticModifier. Places and lengths are in UTF-16 units, as
/// JavaScript counts them.
using ColouredPart = std::array<uint32_t, 5>;

/// @param source The text of a program, which can have mistakes.
/// @param file Its name.
/// @param modules The files that it can import: the text of each, by the name of the module.
/// @return Its parts, in the order of their places.
[[nodiscard]] std::vector<ColouredPart> colouredParts(std::string source,
                                                      std::string const& file,
                                                      std::map<std::string, std::string> modules);

} // namespace endo::playground
