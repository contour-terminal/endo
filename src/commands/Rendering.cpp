// SPDX-License-Identifier: Apache-2.0
#include <core/platform/Types.hpp>
#include <core/tui/ByteSinkOutput.hpp>
#include <core/tui/FilesystemImageProvider.hpp>
#include <core/tui/ImageProvider.hpp>
#include <core/tui/MarkdownRenderer.hpp>
#include <core/tui/Rect.hpp>

#include <tuple>

#include <commands/Rendering.hpp>

namespace endo::commands
{

namespace
{
    /// The size of a terminal that does not tell its own.
    constexpr auto FallbackSize = core::tui::Size { .width = 80, .height = 24 };

    // Cells of a terminal that does not tell its size in pixels.
    constexpr auto FallbackCellWidth = 8;
    constexpr auto FallbackCellHeight = 16;

    /// @return An output for renderers that writes to the command's output.
    [[nodiscard]] core::tui::ByteSinkOutput terminalOutput(Context& context)
    {
        auto const& terminal = context.terminal;
        return core::tui::ByteSinkOutput {
            // The renderer cannot be stopped. Once nobody reads any more, the rest goes nowhere.
            [&context](std::string_view bytes) { std::ignore = context.write(bytes); },
            core::tui::Size { .width = terminal.columns > 0 ? terminal.columns : FallbackSize.width,
                              .height = terminal.rows > 0 ? terminal.rows : FallbackSize.height },
            core::tui::SinkDestination::Terminal
        };
    }
} // namespace

int renderHelp(Context& context, std::string_view markdown)
{
    if (context.output != core::platform::standardOutput() || !core::platform::isTerminal(context.output))
    {
        std::ignore = context.write(markdown) && context.write("\n");
        return 0;
    }

    auto output = terminalOutput(context);
    auto renderer = core::tui::MarkdownRenderer(
        output, core::tui::MarkdownRenderer::defaultTheme(), &context.highlighters);
    renderer.setMaxWidth(output.columns());
    renderer.render(markdown);
    output.flush();
    return 0;
}

void renderDocument(Context& context,
                    std::string_view markdown,
                    std::filesystem::path const& baseDirectory,
                    int indent)
{
    auto const& terminal = context.terminal;
    auto output = terminalOutput(context);
    auto images = core::tui::FilesystemImageProvider(
        core::tui::ImageRenderConfig { .baseDir = baseDirectory,
                                       .cellWidthPx = terminal.widthInPixels > 0 && terminal.columns > 0
                                                          ? terminal.widthInPixels / terminal.columns
                                                          : FallbackCellWidth,
                                       .cellHeightPx = terminal.heightInPixels > 0 && terminal.rows > 0
                                                           ? terminal.heightInPixels / terminal.rows
                                                           : FallbackCellHeight,
                                       .maxColumns = output.columns() - indent },
        [&terminal] { return terminal.sixel && terminal.sixel(); });

    auto renderer = core::tui::MarkdownRenderer(
        output, core::tui::MarkdownRenderer::defaultTheme(), &context.highlighters);
    renderer.setMaxWidth(output.columns());
    renderer.setIndent(indent);
    renderer.setFullWidthMode(true); // double-width/height H1 and H2 titles
    renderer.setImageProvider(&images);
    renderer.render(markdown);
    output.flush();
}

} // namespace endo::commands
