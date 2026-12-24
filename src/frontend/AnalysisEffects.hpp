// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <optional>

#include <frontend/Analysis.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/Modules.hpp>

namespace endo::frontend
{

/// Finds the effects of a symbol, see Analysis::effectsOf().
/// @param analysis A source whose effects were checked.
/// @param catalogue The built-in functions that it was checked with.
/// @param symbol A symbol of it.
/// @return Its effects; nothing if they are not known.
[[nodiscard]] std::optional<ValueEffects> effectsOfSymbol(Analysis const& analysis,
                                                          Catalogue const& catalogue,
                                                          Symbol const& symbol);

} // namespace endo::frontend
