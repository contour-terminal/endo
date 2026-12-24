// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <span>
#include <string>
#include <string_view>

#include <frontend/Diagnostic.hpp>

/// @file Fixes.hpp
/// Corrects a text by what its diagnostics propose.

namespace endo::frontend
{

/// Corrects a text. A diagnostic is corrected as a whole or not at all: if a change of it overlaps with a
/// different one of a diagnostic in front of it, only the first one counts. Line breaks are written as the
/// text has them.
/// @param source The text that the diagnostics are about.
/// @param diagnostics The diagnostics.
/// @return The text with the fixes of all diagnostics.
[[nodiscard]] std::string applyFixes(std::string_view source, std::span<Diagnostic const> diagnostics);

} // namespace endo::frontend
