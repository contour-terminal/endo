// SPDX-License-Identifier: Apache-2.0
#include "MarkdownOutput.hpp"

#include <core/tui/MarkdownRenderer.hpp>
#include <core/tui/TerminalOutput.hpp>

#include <string>

namespace endo
{

MarkdownMode markdownModeOfValues([[maybe_unused]] core::platform::NativeHandle output)
{
#if defined(_WIN32)
    return MarkdownMode::Source;
#else
    return core::platform::isTerminal(output) ? MarkdownMode::Rendered : MarkdownMode::Source;
#endif
}

platform::WriteResult writeMarkdown(core::platform::NativeHandle output,
                                    std::string_view markdown,
                                    MarkdownMode mode,
                                    core::tui::SyntaxHighlighterRegistry const& highlighters)
{
    if (mode == MarkdownMode::Rendered)
    {
        auto terminal = core::tui::TerminalOutput {};
        auto renderer = core::tui::MarkdownRenderer { terminal,
                                                      core::tui::MarkdownRenderer::defaultTheme(),
                                                      &highlighters };
        renderer.render(markdown);
        terminal.flush();
        return platform::WriteResult::Complete;
    }
    return platform::writeAll(output, std::string { markdown } + '\n');
}

} // namespace endo
