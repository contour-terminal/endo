// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <string_view>

#include <frontend/Diagnostic.hpp>
#include <frontend/syntax/PromptLine.hpp>

/// Which lines belong together, for texts that come line by line: rule D9 of docs/internals/prompt.md.
#include <frontend/syntax/WordScope.hpp>

namespace endo::frontend::syntax
{

/// Whether further lines can follow one that starts with a word.
enum class LinesBehind : uint8_t
{
    None,     ///< Only those that are indented.
    Possible, ///< Also others with such a word, as an `else` behind an `elif`.
};

/// A word at the start of a line that goes on with a construct above it, or a character such as `|`. It is
/// never the name of a program.
struct BlockWord
{
    std::string_view word;      ///< The word.
    LinesBehind linesBehind {}; ///< What can follow.
    std::string_view message; ///< What is wrong if nothing above it takes it; empty if the parser says that.
    std::string_view hint;    ///< What to write.
};

/// @param line A line, also with blanks at its start.
/// @return The word that it starts with; null if it is none of these.
[[nodiscard]] BlockWord const* findBlockWord(std::string_view line) noexcept;

/// @param source A text without an error in its syntax.
/// @param last Its last part.
/// @return Whether the part is complete, but a next line can belong to it: its last line is indented, or
///         starts with a word such as `elif`. An empty last line ends it.
[[nodiscard]] bool canGoOn(std::string_view source, LinePart const& last);

/// Guesses whether a line belongs to a part with an error in its syntax. In doubt it does: what was typed as
/// a part of something must not run on its own.
/// @param source The text up to the line.
/// @param start Where the part starts.
/// @param line The next line.
[[nodiscard]] bool seemsToGoOn(std::string_view source,
                               SourceRange const& start,
                               std::string_view line,
                               WordScope const* refused = nullptr);

} // namespace endo::frontend::syntax
