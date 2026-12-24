// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <frontend/Analysis.hpp>
#include <frontend/catalogue/Catalogue.hpp>

namespace endo::frontend
{

/// Finds out what a symbol does, see Analysis::factsOf().
/// @param analysis A source whose effects were checked.
/// @param catalogue The built-in functions that it was checked with.
/// @param symbol A symbol of it.
/// @return What is known about it.
[[nodiscard]] SymbolFacts factsOfSymbol(Analysis const& analysis,
                                        Catalogue const& catalogue,
                                        Symbol const& symbol);

} // namespace endo::frontend
