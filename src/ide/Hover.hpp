// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <optional>
#include <string>
#include <vector>

#include <frontend/Analysis.hpp>

namespace endo::ide
{

/// What is shown about the name or word at a place.
struct Hover
{
    frontend::SourceRange range; ///< The name or word.
    std::string signature;       ///< What it is, as code: `let twice: i64 -> i64`; empty for a word.
    /// The effects that are written at its definition, as `console`; empty if effects were
    /// checked, since `signature` has them then.
    std::vector<std::string> effects;
    std::string text; ///< The comment at its definition, or what the word does. Markdown.
    /// What `signature` and `effects` do not say about it, or that something is not known. What is about
    /// effects, conditions and endings is only there if effects were checked.
    std::vector<std::string> remarks {};
};

/// @param analysis A source.
/// @param position A place in it.
/// @return What is known about the name there, or about the word or sign of the language; nothing if there is
///         neither, and in comments, strings and commands.
[[nodiscard]] std::optional<Hover> hoverAt(frontend::Analysis const& analysis,
                                           frontend::SourcePosition position);

/// @return The whole hover as Markdown.
[[nodiscard]] std::string toMarkdown(Hover const& hover);

} // namespace endo::ide
