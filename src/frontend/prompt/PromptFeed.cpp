// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <format>
#include <string_view>
#include <utility>

#include <frontend/prompt/PromptFeed.hpp>
#include <frontend/syntax/PromptRest.hpp>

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
void PromptFeed::refuse()
{
    _state = State::Refused;
    // Whoever forgets a bracket does not know that the lines below belong to it.
    auto const first = std::string_view { _text }.substr(0, _text.find('\n'));
    _shownLines = syntax::unclosedIn(first, &_frontEnd->scope()) ? 1 : lineCountOf(_text);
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
    if (auto const unclosed = syntax::unclosedIn(text, &_frontEnd->scope()))
        notice += std::format(
            ": the {} in line {} {}", unclosed->what, _firstLine + unclosed->line - 1, unclosed->problem);
    return FeedNotice { std::move(notice) };
}

std::optional<FeedItem> PromptFeed::next()
{
    if (!_line)
    {
        switch (_isAtEnd ? std::exchange(_state, State::Empty) : State::Empty)
        {
            case State::Empty: break;
            case State::Incomplete:
                refuse();
                _shownLines = 1; // The end that is missing can belong to the first line.
                return FeedText { _text };
            case State::Open: return FeedText { std::exchange(_text, {}) };
            case State::Refused: return endRefused();
        }
        return std::nullopt;
    }
    auto const canEnd = _state == State::Open || _state == State::Refused;
    if (canEnd && !_frontEnd->goesOnWith(_text, *_line))
    {
        if (std::exchange(_state, State::Empty) == State::Open)
            return FeedText { std::exchange(_text, {}) }; // The line is read when this has run.
        if (auto notice = endRefused())
            return notice; // The same.
    }

    auto const line = *std::exchange(_line, std::nullopt);
    if (_state == State::Empty)
        _firstLine = _lineCount;
    _text = _state == State::Empty ? line : std::format("{}\n{}", _text, line);
    if (_state == State::Refused)
        return std::nullopt;
    // Below an open block, an empty line does not decide anything yet.
    if (_state == State::Open && line.find_first_not_of(" \t\r") == std::string::npos)
        return std::nullopt;
    switch (_frontEnd->look(_text).status())
    {
        case InputStatus::Empty: _state = State::Empty; return std::nullopt;
        case InputStatus::Incomplete: _state = State::Incomplete; return std::nullopt;
        case InputStatus::Open: _state = State::Open; return std::nullopt;
        case InputStatus::Faulty: refuse(); return FeedText { _text };
        case InputStatus::Ready: break;
    }
    _state = State::Empty;
    return FeedText { std::exchange(_text, {}) };
}

} // namespace endo::frontend
