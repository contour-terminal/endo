// SPDX-License-Identifier: Apache-2.0
#include <shell/engine/TerminalDisplay.hpp>
#include <shell/output/MarkdownOutput.hpp>

#include <core/platform/Types.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <ctime>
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
                                 std::function<ListingSettings()> settings,
                                 platform::SystemInformation const& system):
    _tty { &tty }, _highlighters { &highlighters }, _settings { std::move(settings) }, _system { &system }
{
}

int64_t TerminalDisplay::zoneOffset(int64_t epoch) noexcept
{
    // Beyond these years a calendar of the system gives nothing, and no file has such a time.
    constexpr auto Farthest = int64_t { 1 } << 40U;
    if (!core::platform::isTerminal(_tty->outputFd()) || epoch < -Farthest || epoch > Farthest)
        return 0;
    auto const time = _system->localTime(static_cast<std::time_t>(epoch));
    auto const day = std::chrono::sys_days { std::chrono::year { time.tm_year + 1900 }
                                             / std::chrono::month { static_cast<unsigned>(time.tm_mon + 1) }
                                             / std::chrono::day { static_cast<unsigned>(time.tm_mday) } };
    auto const local = std::chrono::sys_seconds { day } + std::chrono::hours { time.tm_hour }
                       + std::chrono::minutes { time.tm_min } + std::chrono::seconds { time.tm_sec };
    // A system that cannot tell gives a calendar of all zeros.
    return time.tm_mday == 0 ? 0 : local.time_since_epoch().count() - epoch;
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
