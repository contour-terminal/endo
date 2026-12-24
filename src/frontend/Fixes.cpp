// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstddef>
#include <iterator>
#include <map>
#include <ranges>
#include <string>
#include <utility>
#include <vector>

#include <frontend/Fixes.hpp>
#include <frontend/SourcePosition.hpp>

namespace endo::frontend
{

namespace
{
    /// The bytes that a change replaces: the first one, and the one behind the last. An insertion in front of
    /// something else that is replaced comes first.
    using Place = std::pair<std::size_t, std::size_t>;

    /// The changes by their places. No two overlap.
    using Changes = std::map<Place, std::string>;

    /// @return Whether two places overlap. Two insertions at one place do, since their order is not known.
    [[nodiscard]] bool overlap(Place const& left, Place const& right)
    {
        return left == right || (left.first < right.second && right.first < left.second);
    }

    /// @return Whether a change fits to the others: it is one of them, or overlaps with none.
    [[nodiscard]] bool fits(Changes const& changes, Place const& place, std::string const& text)
    {
        if (auto const same = changes.find(place); same != changes.end())
            return same->second == text;
        // The others are in order, so only the neighbours can overlap.
        auto const next = changes.upper_bound(place);
        return (next == changes.end() || !overlap(next->first, place))
               && (next == changes.begin() || !overlap(std::prev(next)->first, place));
    }

    /// @return A text with the line breaks of the file.
    [[nodiscard]] std::string withLineBreaks(std::string const& text, std::string_view lineBreak)
    {
        return text | std::views::split('\n') | std::views::join_with(lineBreak)
               | std::ranges::to<std::string>();
    }

    /// @return The line break of a text: that of its first line.
    [[nodiscard]] std::string_view lineBreakOf(std::string_view source)
    {
        auto const end = source.find('\n');
        return end != std::string_view::npos && end > 0 && source[end - 1] == '\r' ? "\r\n" : "\n";
    }
} // namespace

CorrectedText correctText(std::string_view source, std::span<Diagnostic const> diagnostics)
{
    auto const lines = SourceLines { std::string { source } };
    auto const lineBreak = lineBreakOf(source);
    auto changes = Changes {};
    for (auto const& diagnostic: diagnostics)
    {
        auto const own = diagnostic.fix | std::views::transform([&](TextEdit const& edit) {
                             return std::pair { Place { lines.offsetOf(startOf(edit.range)),
                                                        lines.offsetOf(endOf(edit.range)) },
                                                withLineBreaks(edit.text, lineBreak) };
                         })
                         | std::ranges::to<std::vector>();
        if (std::ranges::all_of(
                own, [&](auto const& change) { return fits(changes, change.first, change.second); }))
            changes.insert(own.begin(), own.end());
    }

    auto result = CorrectedText {};
    auto done = std::size_t { 0 };
    for (auto const& [place, text]: changes)
    {
        result.text += source.substr(done, place.first - done);
        result.text += text;
        result.parts.push_back({ .begin = place.first, .end = place.second, .length = text.size() });
        done = place.second;
    }
    result.text += source.substr(done);
    return result;
}

std::string applyFixes(std::string_view source, std::span<Diagnostic const> diagnostics)
{
    return correctText(source, diagnostics).text;
}

std::size_t movedOffset(std::span<ReplacedPart const> parts, std::size_t offset)
{
    auto added = std::size_t { 0 };
    auto removed = std::size_t { 0 };
    for (auto const& part: parts)
    {
        if (part.end > offset)
            return std::min(part.begin, offset) + added - removed;
        added += part.length;
        removed += part.end - part.begin;
    }
    return offset + added - removed;
}

} // namespace endo::frontend
