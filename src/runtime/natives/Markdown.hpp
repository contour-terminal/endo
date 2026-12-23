// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

/// The functions for Markdown go line by line. They know headings of level 1 to 3, quotes, list items, blocks
/// between lines with three backticks, and bold, italic and code within a line.
namespace endo::runtime::natives
{

/// Whether to print with colors.
enum class Colors : uint8_t
{
    No,
    Yes,
};

/// @param markdown A text in Markdown.
/// @param colors Whether to use colors, as for a terminal.
/// @return What to print for it: formatted if there are colors, otherwise the text as it is and a line break.
[[nodiscard]] std::string renderMarkdown(std::string_view markdown, Colors colors);

/// @param markdown A text in Markdown.
/// @return It as HTML. What looks like HTML in the text is not escaped.
[[nodiscard]] std::string markdownToHtml(std::string_view markdown);

/// @param markdown A text in Markdown.
/// @return It without the signs for its formatting, and without a line break at the end.
[[nodiscard]] std::string markdownToText(std::string_view markdown);

} // namespace endo::runtime::natives
