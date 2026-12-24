// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

#include <frontend/Analysis.hpp>
#include <ide/CompletionSpot.hpp>

namespace endo::ide
{

/// A part of a text, in bytes.
struct TextPart
{
    std::size_t start = 0;  ///< Where it starts.
    std::size_t length = 0; ///< How long it is.
};

/// What a function takes, while a call of it is written.
struct SignatureHelp
{
    std::string label;                ///< The function as it is defined: `add (a: i64) (b: i64) : i64`.
    std::vector<TextPart> parameters; ///< Where each parameter is in the label.
    /// The parameter at the place; nothing if the function does not take so many.
    std::optional<std::size_t> active;
    std::string text; ///< The comment at its definition. Markdown.
};

/// Finds the innermost call around a place, also if its argument there is still missing.
/// @param source The text.
/// @param position The place.
/// @param examine Reads the text, once more with a name at the place.
/// @return The function that is called; nothing if there is no call, or if the function is not known.
[[nodiscard]] std::optional<SignatureHelp> signatureHelpAt(frontend::SourceLines const& source,
                                                           frontend::SourcePosition position,
                                                           Examine const& examine);

} // namespace endo::ide
