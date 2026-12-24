// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstddef>
#include <format>
#include <ranges>
#include <utility>

#include <frontend/Diagnostic.hpp>
#include <frontend/Utf8.hpp>
#include <libunicode/utf8_grapheme_segmenter.h>
#include <libunicode/width.h>

namespace endo::frontend
{

namespace
{
    /// @return The word that opens a diagnostic of the given severity.
    [[nodiscard]] constexpr std::string_view nameOf(Severity severity) noexcept
    {
        switch (severity)
        {
            case Severity::Error: return "error";
            case Severity::Warning: return "warning";
            case Severity::Note: return "note";
        }
        return "error";
    }

    /// @return The line with the given number, counted from 1, without its line break; empty if the
    ///         source has no such line.
    [[nodiscard]] std::string_view lineOf(std::string_view source, uint32_t number) noexcept
    {
        for (auto remaining = number; remaining > 1; --remaining)
        {
            auto const end = source.find('\n');
            if (end == std::string_view::npos)
                return {};
            source.remove_prefix(end + 1);
        }
        auto line = source.substr(0, source.find('\n'));
        if (line.ends_with('\r'))
            line.remove_suffix(1);
        return line;
    }

    /// What stands for a character that a terminal would obey instead of showing it.
    constexpr auto Placeholder = std::string_view { "\uFFFD" };

    /// @return Whether a terminal obeys the character instead of showing it. A tab is not counted.
    [[nodiscard]] constexpr bool isControl(char32_t character) noexcept
    {
        return (character < 0x20 && character != U'\t') || (character >= 0x7F && character <= 0x9F);
    }

    /// @return Whether the character is one of Unicode that ends a line or a paragraph.
    [[nodiscard]] constexpr bool isLineSeparator(char32_t character) noexcept
    {
        return character == 0x2028 || character == 0x2029;
    }

    /// Builds the line that goes under a source line: it indents as far as the range starts and then
    /// has a caret for each terminal column of the range.
    /// @param line The source line.
    /// @param first The column of the first character of the range.
    /// @param last One past the column of the last character of the range.
    [[nodiscard]] std::string caretLine(std::string_view line, size_t first, size_t last)
    {
        auto indent = std::string {};
        auto carets = std::string {};
        auto column = size_t { 1 };

        // A grapheme cluster is what a terminal draws in one piece, so the widths are summed per
        // cluster while the columns of the range count characters.
        for (auto const& cluster: unicode::utf8_grapheme_segmenter { line })
        {
            auto const next = column + cluster.size();
            auto const width = unicode::grapheme_cluster_width(cluster);
            auto const isTab = cluster.front() == U'\t';
            if (next <= first)
            {
                indent.append(isTab ? 1 : width, isTab ? '\t' : ' ');
            }
            else if (column >= last || (isTab && carets.empty()))
            {
                // Behind a caret a tab would not reach as far as the one in the source line, so a
                // range that opens with a tab gets the single caret.
                break;
            }
            else
            {
                carets.append(isTab ? 1 : width, isTab ? '\t' : '^');
            }
            column = next;
        }

        return indent + (carets.empty() ? "^" : carets);
    }

    /// @return The number of characters in a line of UTF-8.
    [[nodiscard]] size_t lengthOf(std::string_view line) noexcept
    {
        auto length = size_t { 0 };
        for (auto const& cluster: unicode::utf8_grapheme_segmenter { line })
            length += cluster.size();
        return length;
    }

    /// @return How many bytes the first characters of a text have.
    [[nodiscard]] size_t bytesOf(std::string_view text, size_t characters)
    {
        auto rest = text;
        for ([[maybe_unused]] auto const index: std::views::iota(size_t { 0 }, characters))
        {
            if (rest.empty())
                break;
            rest.remove_prefix(firstCharacterOf(rest).length);
        }
        return text.size() - rest.size();
    }

    /// The part of a source line that is shown, with the columns of the range in it.
    struct Window
    {
        std::string line; ///< The text, with `…` where it was cut.
        size_t first;     ///< The column of the first character of the range.
        size_t last;      ///< One past the column of the last character of the range.
    };

    /// Cuts a very long line around the place where a range starts.
    /// @param line The source line.
    /// @param length The number of its characters.
    /// @param first The column of the first character of the range.
    /// @param last One past the column of the last character of the range.
    [[nodiscard]] Window windowOf(std::string line, size_t length, size_t first, size_t last)
    {
        constexpr auto MostCharacters = size_t { 200 };
        constexpr auto MostInFront = size_t { 80 };
        if (length <= MostCharacters)
            return { .line = std::move(line), .first = first, .last = last };

        // At the end of the line, more of what is in front is shown.
        auto const begin =
            std::min(first > MostInFront ? first - MostInFront : 1, length + 1 - MostCharacters);
        auto const isCutInFront = begin > 1;
        auto const isCutBehind = begin + MostCharacters <= length;
        auto const* const front = isCutInFront ? "…" : "";
        auto const* const behind = isCutBehind ? "…" : "";
        auto const rest = std::string_view { line }.substr(bytesOf(line, begin - 1));
        auto const text = rest.substr(0, bytesOf(rest, MostCharacters));
        // The `…` in front is a character too.
        auto const offset = isCutInFront ? begin - 2 : 0;
        return { .line = std::format("{}{}{}", front, text, behind),
                 .first = first - offset,
                 .last = last - offset };
    }
} // namespace

Diagnostics::Diagnostics(std::string file): _file { std::move(file) }
{
}

void Diagnostics::error(SourceRange range, std::string message, std::string hint)
{
    add(Severity::Error, range, std::move(message), std::move(hint));
}

void Diagnostics::notSupported(SourceRange range, std::string message)
{
    add(Severity::Error, range, std::move(message), {});
    _diagnostics.back().cause = DiagnosticCause::NotSupported;
}

void Diagnostics::warning(SourceRange range, std::string message, std::string hint)
{
    add(Severity::Warning, range, std::move(message), std::move(hint));
}

void Diagnostics::note(SourceRange range, std::string message)
{
    add(Severity::Note, range, std::move(message), {});
}

void Diagnostics::add(Diagnostic diagnostic)
{
    diagnostic.file = _file;
    _diagnostics.push_back(std::move(diagnostic));
}

bool Diagnostics::hasErrors() const noexcept
{
    return std::ranges::contains(_diagnostics, Severity::Error, &Diagnostic::severity);
}

std::span<Diagnostic const> Diagnostics::all() const noexcept
{
    return _diagnostics;
}

void Diagnostics::add(Severity severity, SourceRange range, std::string message, std::string hint)
{
    _diagnostics.push_back(Diagnostic { .severity = severity,
                                        .message = std::move(message),
                                        .file = _file,
                                        .range = range,
                                        .hint = std::move(hint) });
}

std::string printable(std::string_view text, Tabs tabs)
{
    auto result = std::string {};
    result.reserve(text.size());
    while (!text.empty())
    {
        auto const [character, length] = firstCharacterOf(text);
        auto const isShown = character != ReplacementCharacter && !isControl(character)
                             && !isLineSeparator(character) && (character != U'\t' || tabs == Tabs::Keep)
                             && lookOf(character) != CharacterLook::DirectionChange;
        result += isShown ? text.substr(0, length) : Placeholder;
        text.remove_prefix(length);
    }
    return result;
}

std::string printableLines(std::string_view text)
{
    auto result = std::string {};
    result.reserve(text.size());
    for (auto const line: std::views::split(text, '\n'))
    {
        result += printable(std::string_view { line });
        result += '\n';
    }
    // split() gives one line more than there are line feeds, and none at all for an empty text.
    if (!result.empty())
        result.pop_back();
    return result;
}

std::optional<Excerpt> excerptOf(SourceRange const& range, std::string_view source)
{
    // Line 0 does not exist: the diagnostic is about the file as a whole.
    if (range.line == 0)
        return std::nullopt;
    if (source.starts_with(ByteOrderMark))
        source.remove_prefix(ByteOrderMark.size());
    auto line = printable(lineOf(source, range.line));

    // One past the last character of the line is a place of its own: something is missing there.
    auto const length = lengthOf(line);
    auto const behindLine = length + 1;
    auto const lastInLine =
        range.endLine > range.line ? behindLine : std::min<size_t>(range.endColumn, behindLine);
    auto window =
        windowOf(std::move(line), length, std::clamp<size_t>(range.column, 1, behindLine), lastInLine);
    // The range can go on behind the part that is shown.
    auto const last = std::min(window.last, lengthOf(window.line) + 1);
    auto marks = caretLine(window.line, window.first, last);
    return Excerpt { .line = std::move(window.line),
                     .start = window.first - 1,
                     .length = std::max(last, window.first + 1) - window.first,
                     .marks = std::move(marks) };
}

std::string formatDiagnostic(Diagnostic const& diagnostic, std::string_view source)
{
    auto const& range = diagnostic.range;
    auto text = std::format("{}: {}\n  --> {}{}",
                            nameOf(diagnostic.severity),
                            printable(diagnostic.message),
                            printable(diagnostic.file, Tabs::Replace),
                            // A typed line has no name.
                            diagnostic.file.empty() || range.line == 0 ? "" : ":");

    if (auto const excerpt = excerptOf(range, source))
        text +=
            std::format("{}:{}\n  | {}\n    {}\n", range.line, range.column, excerpt->line, excerpt->marks);
    else
        text += '\n';

    if (!diagnostic.hint.empty())
        text += std::format("  fix: {}\n", printable(diagnostic.hint));
    return text;
}

} // namespace endo::frontend
