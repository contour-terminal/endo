// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>

#include <format/FormatConfig.hpp>
#include <frontend/Diagnostic.hpp>
#include <frontend/SourcePosition.hpp>
#include <frontend/syntax/Syntax.hpp>

/// Formats less than a whole file: some lines, or the line that is being typed.
namespace endo::format
{

/// Lines of a text.
struct LineSpan
{
    uint32_t first = 1; ///< The first one, counted from 1.
    uint32_t last = 1;  ///< The last one, counted from 1.
};

/// Formats the statements of the top level that have a part in some lines, as formatStrict() does. The lines
/// between them stay as they are.
/// @param lines The text of the file.
/// @param fileName Its name, for messages.
/// @param span The lines.
/// @param config How to format.
/// @return What to change; nothing if there is no such statement, or if it is formatted already. Otherwise
///         the messages about the mistakes of the file, each ending with a line feed.
[[nodiscard]] std::expected<std::optional<frontend::TextEdit>, std::string> formatPart(
    frontend::SourceLines const& lines,
    std::string_view fileName,
    LineSpan span,
    FormatConfig const& config = {});

/// Finds the indentation of a line that has just been started with a line break: one level more behind what
/// opens a block, such as a `=` or `->`, and otherwise that of the line in front of it.
/// @param lines The text of the file, with the line break.
/// @param file The syntax tree of the text, whose comments count.
/// @param position The place behind the line break and what the editor has put there.
/// @param config How wide a level is.
/// @return What to change; nothing if the line is indented like that already.
[[nodiscard]] std::optional<frontend::TextEdit> indentNewLine(frontend::SourceLines const& lines,
                                                              frontend::syntax::File const& file,
                                                              frontend::SourcePosition position,
                                                              FormatConfig const& config = {});

/// Puts the `|` of an arm that has just been typed below that of the arm in front of it, or below the `match`
/// or `try`.
/// @param lines The text of the file, with the `|`.
/// @param position The place behind the `|`.
/// @return What to change; nothing if it stands there already, or if it starts no arm.
[[nodiscard]] std::optional<frontend::TextEdit> alignArm(frontend::SourceLines const& lines,
                                                         frontend::SourcePosition position);

} // namespace endo::format
