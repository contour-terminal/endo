// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <format>
#include <string_view>
#include <utility>

#include <frontend/prompt/PromptFeed.hpp>
#include <frontend/syntax/HereDocument.hpp>
#include <frontend/syntax/PromptRest.hpp>
#include <frontend/syntax/PromptText.hpp>

namespace endo::frontend
{

namespace
{
    [[nodiscard]] std::size_t lineCountOf(std::string_view text)
    {
        return static_cast<std::size_t>(std::ranges::count(text, '\n')) + 1;
    }
} // namespace

/// Notes that the text does not run. What belongs to it is dropped from now on.
/// @param diagnostics What is wrong with it if its last line was taken along for an operand that was missing;
///                    else nothing.
void PromptFeed::refuse(std::span<Diagnostic const> diagnostics)
{
    _state = State::Refused;
    // Whoever forgets a bracket does not know that the lines below belong to it.
    auto const first = std::string_view { _text }.substr(0, _text.find('\n'));
    _shownLines = syntax::unclosedIn(first, &_reader->scope()) ? 1 : lineCountOf(_text);
    // Then no message is about that line if the mistake is above it.
    auto lastLine = std::size_t { 0 };
    for (auto const& diagnostic: diagnostics)
        if (diagnostic.severity == Severity::Error)
            lastLine = std::max(lastLine, std::size_t { diagnostic.range.line });
    if (lastLine > 0)
        _shownLines = std::min(_shownLines, lastLine);
    noteRefusedHereDocument();
}

/// Finds out whether the refused text ends in a here-document, and which words can end that one.
void PromptFeed::noteRefusedHereDocument()
{
    // Behind a `\`, the word can go on in the next line, where hereWordsIn() does not see it.
    if (!_text.contains("\\\n") && !_text.contains("\\\r\n")
        && syntax::isHereTextOpen(_text, _reader->scope()))
        _endWords = syntax::hereWordsIn(_text);
}

/// @param line The next line.
/// @return Whether the text only lacks an operand, and an empty line has ended it. What comes behind that
/// line
///         belongs to it only if it is indented or makes it right.
bool PromptFeed::isEndedBefore(std::string const& line) const
{
    auto const last = _text.rfind('\n');
    if (last == std::string::npos
        || !syntax::withoutBlanks(std::string_view { _text }.substr(last + 1)).empty()
        || syntax::withoutBlanks(line).empty() || syntax::startsWithBlank(line))
        return false;
    auto const lines = std::string_view { _text }.substr(0, _text.find_last_not_of(" \t\r\n") + 1);
    auto const end = syntax::endOfRest(lines);
    return (end == syntax::RestEnd::Closed || end == syntax::RestEnd::BehindOperator)
           && _reader->look(std::format("{}\n{}", _text, line)).status() == InputStatus::Faulty;
}

/// @return What was dropped with a refused text; nothing if no line was.
std::optional<FeedItem> PromptFeed::endRefused()
{
    auto const text = std::exchange(_text, {});
    auto const last = lineCountOf(std::string_view { text }.substr(0, text.find_last_not_of(" \t\r\n") + 1));
    if (last <= _shownLines)
        return std::nullopt;
    auto const from = _firstLine + _shownLines;
    auto const to = _firstLine + last - 1;
    auto notice =
        from == to ? std::format("line {} belongs", from) : std::format("lines {} to {} belong", from, to);
    notice += std::format(" to the refused line {} and did not run", _firstLine);
    if (auto const unclosed = syntax::unclosedIn(text, &_reader->scope()))
        notice += std::format(
            ": the {} in line {} {}", unclosed->what, _firstLine + unclosed->line - 1, unclosed->problem);
    return FeedNotice { std::move(notice) };
}

/// @param line The next line below an open here-document.
/// @return Whether it can be its end word. Any other line is a part of its text, whatever stands in it.
bool PromptFeed::canEndText(std::string_view line) const
{
    line.remove_prefix(std::min(line.find_first_not_of('\t'), line.size()));
    return _endWords.contains(line.substr(0, line.find_last_not_of(" \t\r") + 1));
}

std::optional<FeedItem> PromptFeed::next()
{
    // To look at the whole text again for each of its lines would take longer and longer.
    if (_line && !_endWords.empty() && !canEndText(*_line))
    {
        _text.append("\n").append(*std::exchange(_line, std::nullopt));
        return std::nullopt;
    }
    if (!_line)
    {
        switch (_isAtEnd ? std::exchange(_state, State::Empty) : State::Empty)
        {
            case State::Empty: break;
            case State::Incomplete:
                refuse({});
                _shownLines = 1; // The end that is missing can belong to the first line.
                return FeedText { _text };
            case State::Open: return FeedText { std::exchange(_text, {}) };
            case State::Refused: return endRefused();
        }
        return std::nullopt;
    }
    _endWords.clear();
    auto const canEnd = _state == State::Open || _state == State::Refused;
    if (canEnd && !_reader->goesOnWith(_text, *_line))
    {
        if (std::exchange(_state, State::Empty) == State::Open)
            return FeedText { std::exchange(_text, {}) }; // The line is read when this has run.
        if (auto notice = endRefused())
            return notice; // The same.
    }

    if (_state == State::Incomplete && isEndedBefore(*_line))
    {
        _state = State::Empty;
        return FeedText { std::exchange(_text, {}) }; // It is refused. The line is on its own.
    }

    auto const line = *std::exchange(_line, std::nullopt);
    auto const isTaken = _state == State::Incomplete && !syntax::startsWithBlank(line);
    if (_state == State::Empty)
        _firstLine = _lineCount;
    _text = _state == State::Empty ? line : std::format("{}\n{}", _text, line);
    if (_state == State::Refused)
    {
        noteRefusedHereDocument();
        return std::nullopt;
    }
    // Below an open block, an empty line does not decide anything yet.
    if (_state == State::Open && line.find_first_not_of(" \t\r") == std::string::npos)
        return std::nullopt;
    auto const seen = _reader->look(_text);
    switch (seen.status())
    {
        case InputStatus::Empty: _state = State::Empty; return std::nullopt;
        case InputStatus::Incomplete:
            _state = State::Incomplete;
            if (auto const unclosed = syntax::unclosedIn(_text);
                unclosed && unclosed->what == "here-document")
                _endWords = syntax::hereWordsIn(_text);
            return std::nullopt;
        case InputStatus::Open: _state = State::Open; return std::nullopt;
        case InputStatus::Faulty:
            refuse(isTaken ? seen.diagnostics() : std::span<Diagnostic const> {});
            return FeedText { _text };
        case InputStatus::Ready: break;
    }
    _state = State::Empty;
    return FeedText { std::exchange(_text, {}) };
}

} // namespace endo::frontend
