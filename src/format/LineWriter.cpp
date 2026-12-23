// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <ranges>
#include <utility>

#include <format/LineWriter.hpp>

namespace endo::format
{

using frontend::syntax::Comment;
using frontend::syntax::CommentPlace;

namespace
{
    /// @return The number of code points of a text in UTF-8.
    [[nodiscard]] std::size_t widthOf(std::string_view text) noexcept
    {
        constexpr auto ContinuationMask = 0b1100'0000U;
        constexpr auto ContinuationBits = 0b1000'0000U;
        return static_cast<std::size_t>(std::ranges::count_if(text, [](char byte) {
            return (static_cast<unsigned char>(byte) & ContinuationMask) != ContinuationBits;
        }));
    }
} // namespace

std::string LineWriter::indentation() const
{
    auto text = std::string {};
    for ([[maybe_unused]] auto const level: std::views::iota(0U, _level))
        text += _config.indentString();
    return text;
}

void LineWriter::write(std::string_view text)
{
    if (text.empty())
        return;
    if (_line.empty())
        _line = indentation();
    _line += text;
    if (_isTrying && text.contains('\n'))
        _failed = true;
}

void LineWriter::newline()
{
    if (_isTrying)
    {
        _failed = true;
        return;
    }
    _lastHasComment = !_behind.empty();
    if (_behind.empty())
    {
        _lines.push_back(std::exchange(_line, {}));
        return;
    }
    // Only one comment fits behind a line.
    _lines.push_back(std::exchange(_line, {}) + " " + _behind.front());
    for (auto const& comment: _behind | std::views::drop(1))
        _lines.push_back(indentation() + comment);
    _behind.clear();
}

void LineWriter::blankLine()
{
    if (!_isTrying && _line.empty() && !_lines.empty() && !_lines.back().empty())
    {
        _lines.emplace_back();
        _lastHasComment = false;
    }
}

void LineWriter::separateAt(std::size_t line)
{
    // The line with this number can be the current one, which has not been ended yet.
    auto const isText =
        line < _lines.size() ? !_lines[line].empty() : line == _lines.size() && !_line.empty();
    if (line > 0 && isText && !_lines[line - 1].empty())
        _lines.insert(_lines.begin() + static_cast<std::ptrdiff_t>(line), std::string {});
}

std::size_t LineWriter::offsetOf(Comment const& comment) const
{
    return _source.offsetOf(frontend::startOf(comment.range));
}

Comment const* LineWriter::nextComment() const noexcept
{
    return _next < _comments.size() ? &_comments[_next] : nullptr;
}

bool LineWriter::hasCommentBetween(std::size_t first, std::size_t last) const
{
    return std::ranges::any_of(_comments | std::views::drop(_next), [&](Comment const& comment) {
        auto const offset = offsetOf(comment);
        return offset >= first && offset < last;
    });
}

void LineWriter::writeOwnLine(std::string_view text)
{
    if (_line.empty())
        _lines.push_back(indentation() + std::string { text });
    else // The line has been started already, so the comment goes above it.
        _lines.push_back(_line.substr(0, _line.find_first_not_of(" \t")) + std::string { text });
    _lastHasComment = true;
}

void LineWriter::writeBehind(std::string_view text)
{
    if (!_line.empty())
    {
        _behind.emplace_back(text);
    }
    else if (!_lines.empty() && !_lines.back().empty() && !_lastHasComment)
    {
        _lines.back() += " " + std::string { text };
        _lastHasComment = true;
    }
    else
    {
        writeOwnLine(text);
    }
}

void LineWriter::commentsBefore(std::size_t offset)
{
    while (_next < _comments.size() && offsetOf(_comments[_next]) < offset)
    {
        if (_isTrying)
        {
            _failed = true;
            return;
        }
        auto const& comment = _comments[_next];
        ++_next;
        if (comment.place == CommentPlace::BehindCode)
        {
            writeBehind(comment.text);
            continue;
        }
        // An empty line in front of it stays.
        if (comment.range.line > 1
            && _source.line(comment.range.line - 1).find_first_not_of(" \t") == std::string_view::npos)
            blankLine();
        writeOwnLine(comment.text);
        if (_source.line(comment.range.endLine + 1).find_first_not_of(" \t") == std::string_view::npos
            && comment.range.endLine < _source.positionAt(_source.source().size()).line)
            blankLine();
    }
}

void LineWriter::commentsBehind(std::size_t offset)
{
    auto const line = _source.positionAt(offset).line;
    while (_next < _comments.size() && _comments[_next].place == CommentPlace::BehindCode
           && _comments[_next].range.line == line && offsetOf(_comments[_next]) >= offset)
    {
        if (_isTrying)
        {
            _failed = true;
            return;
        }
        writeBehind(_comments[_next++].text);
    }
}

void LineWriter::skipComments(std::size_t offset)
{
    while (_next < _comments.size() && offsetOf(_comments[_next]) < offset)
        ++_next;
}

void LineWriter::copyLines(std::size_t firstLine, std::size_t lastLine)
{
    for (auto const line: std::views::iota(firstLine, lastLine + 1))
        _lines.emplace_back(_source.line(static_cast<uint32_t>(line)));
    _lastHasComment = true;
}

std::size_t LineWriter::column() const noexcept
{
    return widthOf(_line.empty() ? indentation() : _line);
}

LineWriter::Trial LineWriter::begin()
{
    auto trial = Trial { .line = _line, .next = _next, .wasTrying = _isTrying, .hadFailed = _failed };
    _isTrying = true;
    _failed = false;
    return trial;
}

bool LineWriter::commit(Trial trial, bool unlimited)
{
    auto const fits = !_failed && (unlimited || widthOf(_line) <= _config.maxLineWidth);
    _isTrying = trial.wasTrying;
    _failed = trial.hadFailed;
    if (!fits)
    {
        _line = std::move(trial.line);
        _next = trial.next;
    }
    return fits;
}

std::string LineWriter::finish()
{
    if (!_line.empty())
        newline();
    commentsBefore(_source.source().size() + 1);
    while (!_lines.empty() && _lines.back().empty())
        _lines.pop_back();
    auto text = std::string {};
    for (auto const& line: _lines)
        text += line + "\n";
    if (!_config.trailingNewline && !text.empty())
        text.pop_back();
    return text;
}

} // namespace endo::format
