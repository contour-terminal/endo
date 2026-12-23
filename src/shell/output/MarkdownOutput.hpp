// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file MarkdownOutput.hpp
/// @brief Shows a text that is Markdown. Knows only the text, so whatever has one can use it.

#include <core/platform/Types.hpp>
#include <core/tui/GenericSyntaxHighlighter.hpp>

#include <cstdint>
#include <string_view>

#include <platform/Streams.hpp>

namespace endo
{

/// How Markdown is shown.
enum class MarkdownMode : uint8_t
{
    Source,   ///< As it is, and a line break. For pipes and files.
    Rendered, ///< With headings, tables and colors. For a terminal.
};

/// @param output Where a value is shown.
/// @return How a value that is Markdown is shown there. On Windows it is never rendered.
[[nodiscard]] MarkdownMode markdownModeOfValues(core::platform::NativeHandle output);

/// Shows Markdown.
/// @param output Where MarkdownMode::Source writes to. MarkdownMode::Rendered always uses the standard
/// output.
/// @param markdown The text.
/// @param mode How it is shown.
/// @param highlighters The languages of code blocks.
/// @return What writing ended with. For MarkdownMode::Rendered that is not known, so it is Complete.
platform::WriteResult writeMarkdown(core::platform::NativeHandle output,
                                    std::string_view markdown,
                                    MarkdownMode mode,
                                    core::tui::SyntaxHighlighterRegistry const& highlighters);

} // namespace endo
