// SPDX-License-Identifier: Apache-2.0
#include "MarkdownOutput.hpp"

#include <core/tui/MarkdownRenderer.hpp>
#include <core/tui/TerminalOutput.hpp>

#include <tuple>

namespace endo
{

void writeMarkdown(core::platform::NativeHandle output,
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
        return;
    }
    // There is nobody to tell if the reader is gone.
    std::ignore = core::platform::platformWrite(output, markdown.data(), markdown.size());
    std::ignore = core::platform::platformWrite(output, "\n", 1);
}

} // namespace endo
