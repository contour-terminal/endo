// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <span>
#include <string>
#include <vector>

#include <frontend/Analysis.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/Ownership.hpp>

namespace endo::frontend
{

/// Finds out who closes the values of a symbol, see Analysis::ownersOf().
/// @param analysis A source.
/// @param ownership Who finishes which value in it.
/// @param catalogue The built-in functions that it was checked with.
/// @param symbol A symbol of it.
/// @param parameters The names of its parameters.
/// @return The lines about it.
[[nodiscard]] std::vector<std::string> ownersOfSymbol(Analysis const& analysis,
                                                      Ownership const& ownership,
                                                      Catalogue const& catalogue,
                                                      Symbol const& symbol,
                                                      std::span<std::string const> parameters);

} // namespace endo::frontend
