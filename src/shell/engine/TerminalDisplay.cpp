// SPDX-License-Identifier: Apache-2.0
#include <shell/engine/TerminalDisplay.hpp>
#include <shell/output/MarkdownOutput.hpp>

#include <algorithm>
#include <exception>
#include <format>
#include <tuple>
#include <utility>

namespace endo::engine
{

namespace
{
    /// Shows something. An exception, for which there is hardly another reason than too little memory, must
    /// not reach the program that runs.
    template <typename Show>
    platform::WriteResult guarded(Show const& show) noexcept
    {
        try
        {
            return show();
        }
        catch (std::exception const&)
        {
            return platform::WriteResult::Failed;
        }
    }

    /// What a mistake is called and how much it weighs, by its severity.
    std::pair<std::string_view, MistakeWeight> lookOf(frontend::Severity severity)
    {
        switch (severity)
        {
            case frontend::Severity::Warning: return { "warning", MistakeWeight::Warning };
            case frontend::Severity::Note: return { "note", MistakeWeight::Note };
            case frontend::Severity::Error: break;
        }
        return { "error", MistakeWeight::Error };
    }

    /// @return Where a mistake is, as text; empty if there is nothing to tell.
    std::string placeOf(frontend::Diagnostic const& diagnostic)
    {
        auto const& range = diagnostic.range;
        // There is no line 0: it is about the file as a whole.
        if (range.line == 0)
            return frontend::printable(diagnostic.file);
        // A typed line has no file. Today's shell calls it by this name.
        auto const file = diagnostic.file.empty() ? "stdin" : frontend::printable(diagnostic.file);
        return std::format("{}:{}:{}", file, range.line, range.column);
    }
} // namespace

TerminalDisplay::TerminalDisplay(TTY const& tty,
                                 core::tui::SyntaxHighlighterRegistry const& highlighters,
                                 std::function<ListingSettings()> settings):
    _tty { &tty }, _highlighters { &highlighters }, _settings { std::move(settings) }
{
}

platform::WriteResult TerminalDisplay::table(runtime::Table const& table) noexcept
{
    return guarded([&] { return writeTable(*_tty, _tty->outputFd(), table, _settings()); });
}

platform::WriteResult TerminalDisplay::markdown(std::string_view content) noexcept
{
    return guarded([&] {
        auto const output = _tty->outputFd();
        return writeMarkdown(output, content, markdownModeOfValues(output), *_highlighters);
    });
}

platform::WriteResult TerminalDisplay::text(std::string_view text) noexcept
{
    return guarded([&] { return platform::writeAll(_tty->outputFd(), std::string { text } + '\n'); });
}

TerminalMessages::TerminalMessages(runtime::Host& host, LineColors colors):
    _host { &host }, _colors { std::move(colors) }
{
}

void TerminalMessages::show(frontend::Diagnostic const& diagnostic, std::string_view source)
{
    auto const [label, weight] = lookOf(diagnostic.severity);
    auto mistake = Mistake { .label = std::string { label },
                             .weight = weight,
                             .message = frontend::printableLines(diagnostic.message),
                             .place = placeOf(diagnostic) };
    if (!diagnostic.hint.empty())
        mistake.hints.push_back(frontend::printable(diagnostic.hint));
    if (auto excerpt = frontend::excerptOf(diagnostic.range, source); excerpt && !source.empty())
    {
        auto line = MistakeLine { .number = diagnostic.range.line,
                                  .text = std::move(excerpt->line),
                                  .start = excerpt->start,
                                  .length = excerpt->length,
                                  .marks = std::move(excerpt->marks) };
        std::ranges::replace(line.marks, '^', '~');
        // With colors, the line itself is underlined. If something is missing behind it, a blank shows that.
        auto const isStart = [](char byte) {
            return (static_cast<unsigned char>(byte) & 0b1100'0000) != 0b1000'0000;
        };
        if (_colors && std::cmp_greater_equal(line.start, std::ranges::count_if(line.text, isStart)))
            line.text += ' ';
        mistake.source = std::move(line);
    }
    write(formatMistake(mistake, _colors));
}

void TerminalMessages::show(std::string_view text)
{
    // It can quote anything, such as the name of a file.
    write(frontend::printableLines(text));
}

void TerminalMessages::write(std::string const& text)
{
    // There is nobody left to tell if this cannot be written.
    std::ignore = _host->write(runtime::Stream::Error, text + '\n');
}

} // namespace endo::engine
