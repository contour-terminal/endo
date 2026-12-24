// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/Diagnostic.hpp>

/// @file Fixes.hpp
/// Corrects a text by what its diagnostics propose.

namespace endo::frontend
{

/// A part of a text that was replaced, in bytes of the old text.
struct ReplacedPart
{
    std::size_t begin = 0;  ///< Where it started.
    std::size_t end = 0;    ///< Where it ended; the same as `begin` if something was only inserted.
    std::size_t length = 0; ///< How long the new part is.
};

/// A text with its corrections.
struct CorrectedText
{
    std::string text;                ///< The new text.
    std::vector<ReplacedPart> parts; ///< What is new in it, in the order of the places.
};

/// Corrects a text. A diagnostic is corrected as a whole or not at all: if a change of it overlaps with a
/// different one of a diagnostic in front of it, only the first one counts. Line breaks are written as the
/// text has them.
/// @param source The text that the diagnostics are about.
/// @param diagnostics The diagnostics.
/// @return The text with the fixes of all diagnostics, and where they are.
[[nodiscard]] CorrectedText correctText(std::string_view source, std::span<Diagnostic const> diagnostics);

/// Does the same without the places.
/// @return The text with the fixes of all diagnostics.
[[nodiscard]] std::string applyFixes(std::string_view source, std::span<Diagnostic const> diagnostics);

/// @param parts What was replaced in a text, see CorrectedText.
/// @param offset A number of bytes in the old text.
/// @return Where the character behind them is in the new text. What was inserted in front of it stays in
/// front
///         of it. If the character is gone, that is the start of what replaced it.
[[nodiscard]] std::size_t movedOffset(std::span<ReplacedPart const> parts, std::size_t offset);

} // namespace endo::frontend
