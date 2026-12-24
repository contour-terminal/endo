// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <iterator>
#include <utility>

#include <frontend/SourcePosition.hpp>
#include <frontend/Utf8.hpp>

namespace endo::frontend
{

namespace
{
    /// @return The number of UTF-16 units of a character.
    [[nodiscard]] constexpr uint32_t unitsOf(char32_t character) noexcept
    {
        constexpr auto FirstWithTwo = char32_t { 0x10000 };
        return character < FirstWithTwo ? 1 : 2;
    }
} // namespace

uint32_t columnsOf(std::string_view text) noexcept
{
    auto count = uint32_t { 0 };
    while (!text.empty())
    {
        text.remove_prefix(firstCharacterOf(text).length);
        ++count;
    }
    return count;
}

SourceRange nameAtStart(SourceRange const& range, std::string_view name) noexcept
{
    return { .line = range.line,
             .column = range.column,
             .endLine = range.line,
             .endColumn = range.column + columnsOf(name) };
}

SourceLines::SourceLines(std::string source): _source { std::move(source) }
{
    _starts.push_back(_source.starts_with(ByteOrderMark) ? ByteOrderMark.size() : 0);
    auto end = _source.find('\n');
    while (end != std::string::npos)
    {
        _starts.push_back(end + 1);
        end = _source.find('\n', end + 1);
    }
}

std::string_view SourceLines::line(uint32_t line) const noexcept
{
    if (line == 0 || line > _starts.size())
        return {};
    auto const start = _starts[line - 1];
    auto const end = line < _starts.size() ? _starts[line] - 1 : _source.size();
    auto text = std::string_view { _source }.substr(start, end - start);
    // At the end of the text a CR alone is no line break.
    if (line < _starts.size() && text.ends_with('\r'))
        text.remove_suffix(1);
    return text;
}

std::size_t SourceLines::offsetOf(SourcePosition position) const
{
    if (position.line > _starts.size())
        return _source.size();
    auto const text = line(position.line);
    auto offset = std::size_t { 0 };
    auto column = uint32_t { 1 };
    while (column < position.column && offset < text.size())
    {
        offset += firstCharacterOf(text.substr(offset)).length;
        ++column;
    }
    return _starts[std::max(position.line, 1U) - 1] + offset;
}

SourcePosition SourceLines::positionAt(std::size_t offset) const
{
    // The first start can be behind a byte order mark, and an offset in front of that is the start too.
    auto const next = std::ranges::upper_bound(_starts, std::max(offset, _starts.front()));
    auto const start = *std::prev(next);
    auto position = SourcePosition { .line = static_cast<uint32_t>(next - _starts.begin()), .column = 1 };
    auto const text = line(position.line);
    auto const wanted = std::max(offset, start) - start;
    auto passed = std::size_t { 0 };
    while (passed < text.size())
    {
        passed += firstCharacterOf(text.substr(passed)).length;
        if (passed > wanted)
            break;
        ++position.column;
    }
    return position;
}

Utf16Position SourceLines::toUtf16(SourcePosition position) const
{
    // So that a place that does not exist is counted at the nearest one.
    auto const place = positionAt(offsetOf(position));
    auto text = line(place.line);
    auto result = Utf16Position { .line = place.line - 1,
                                  .character = place.line == 1 && _starts.front() > 0 ? 1U : 0U };
    auto column = uint32_t { 1 };
    while (column < place.column)
    {
        auto const character = firstCharacterOf(text);
        result.character += unitsOf(character.value);
        text.remove_prefix(character.length);
        ++column;
    }
    return result;
}

SourcePosition SourceLines::fromUtf16(Utf16Position position) const
{
    if (position.line >= _starts.size())
        return positionAt(_source.size());
    auto text = line(position.line + 1);
    auto result = SourcePosition { .line = position.line + 1, .column = 1 };
    auto units = position.line == 0 && _starts.front() > 0 ? uint32_t { 1 } : uint32_t { 0 };
    while (!text.empty())
    {
        auto const character = firstCharacterOf(text);
        units += unitsOf(character.value);
        if (units > position.character)
            break;
        text.remove_prefix(character.length);
        ++result.column;
    }
    return result;
}

} // namespace endo::frontend
