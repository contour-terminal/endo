// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <optional>

#include <frontend/Analysis.hpp>

namespace endo::ide
{

/// @param analysis A source.
/// @param position A place in it.
/// @return Where the name at the place is defined, maybe in another file. Nothing if there is no name, and
/// for
///         what is built in.
[[nodiscard]] std::optional<frontend::DefinitionPlace> definitionAt(frontend::Analysis const& analysis,
                                                                    frontend::SourcePosition position);

} // namespace endo::ide
