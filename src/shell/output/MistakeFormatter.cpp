// SPDX-License-Identifier: Apache-2.0
#include "MistakeFormatter.hpp"

#include <algorithm>
#include <format>
#include <ranges>
#include <span>

#include <libunicode/utf8_grapheme_segmenter.h>

namespace endo
{

namespace
{
    using core::tui::RgbColor;

    constexpr auto Bold = std::string_view { "\033[1m" };
    constexpr auto Reset = std::string_view { "\033[m" };

    [[nodiscard]] std::string foreground(RgbColor const& color)
    {
        return std::format("\033[38;2;{};{};{}m", color.r, color.g, color.b);
    }

    /// @return Escape sequences for a bold text with a curly line of a color under it.
    [[nodiscard]] std::string curlyUnderline(RgbColor const& color)
    {
        return std::format("\033[1;4:3m\033[58:2:{}:{}:{}m", color.r, color.g, color.b);
    }

    [[nodiscard]] RgbColor const& colorOf(MistakeWeight weight, core::tui::Theme const& theme)
    {
        switch (weight)
        {
            case MistakeWeight::Warning: return theme.colors.warning;
            case MistakeWeight::Note: return theme.colors.info;
            case MistakeWeight::Error: break;
        }
        return theme.colors.error;
    }

    /// Appends the line of the source with a color for each grapheme cluster, and a line under what is wrong.
    void appendColored(std::string& out,
                       MistakeLine const& line,
                       std::span<RgbColor const> colors,
                       RgbColor const& underline)
    {
        auto const clusters = unicode::utf8_grapheme_segmenter { line.text };
        auto cluster = clusters.begin();
        // The colors count clusters, but the place of the mistake counts characters.
        auto character = std::size_t { 0 };
        for (auto const& color: colors)
        {
            if (cluster == clusters.end())
                return;
            auto const next = character + (*cluster).size();
            auto const* const start = cluster._clusterStart;
            ++cluster;
            out += foreground(color);
            if (next > line.start && character < line.start + line.length)
                out += curlyUnderline(underline);
            out.append(start, cluster._clusterStart);
            out += Reset;
            character = next;
        }
        // Behind the last color
        out.append(cluster._clusterStart, clusters.end()._clusterStart);
    }
} // namespace

std::string formatMistake(Mistake const& mistake, LineColors const& colors)
{
    auto const& theme = core::tui::currentTheme();
    auto const useColor = static_cast<bool>(colors);
    auto const muted = useColor ? foreground(theme.colors.textMuted) : std::string {};
    auto const bold = useColor ? Bold : std::string_view {};
    auto const reset = useColor ? Reset : std::string_view {};
    auto const colorOfWeight = useColor ? foreground(colorOf(mistake.weight, theme)) : std::string {};

    auto out = std::format(
        "{}{}{}: {}{}{}{}", bold, colorOfWeight, mistake.label, reset, bold, mistake.message, reset);
    if (!mistake.place.empty())
        out += std::format("\n{} --> {}{}", muted, mistake.place, reset);

    if (mistake.source)
    {
        auto const number = std::to_string(mistake.source->number);
        auto const gutter = std::string(number.size() + 1, ' ');
        out += std::format("\n{}{}|{}", muted, gutter, reset);
        out += std::format("\n{}{} | {}", muted, number, reset);
        if (useColor)
            appendColored(out, *mistake.source, colors(mistake.source->text), colorOf(mistake.weight, theme));
        else
            out += mistake.source->text;
        if (!useColor && !mistake.source->marks.empty())
            out += std::format("\n{}| {}", gutter, mistake.source->marks);
        out += std::format("\n{}{}|{}", muted, gutter, reset);
    }

    auto const info = useColor ? foreground(theme.colors.info) : std::string {};
    for (auto const& hint: mistake.hints)
        out += std::format("\n{}  = {}{}{}hint{}: {}", muted, reset, bold, info, reset, hint);
    return out;
}

} // namespace endo
