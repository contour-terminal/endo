// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <optional>

#include <frontend/Analysis.hpp>

namespace endo::ide
{

/// @param function A type.
/// @param arguments A number of arguments.
/// @return The type of what is left when it is called with so many, as far as it is a function.
[[nodiscard]] frontend::Scheme resultOf(frontend::Scheme function, std::size_t arguments = 1);

/// @param analysis A source.
/// @param symbol One of its symbols.
/// @return The type that is shown for it; for a field its own, not that of a function that reads it. Nothing
///         if it has none, or if that is not known.
[[nodiscard]] std::optional<frontend::Scheme> shownTypeOf(frontend::Analysis const& analysis,
                                                          frontend::Symbol const& symbol);

} // namespace endo::ide
