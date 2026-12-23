// SPDX-License-Identifier: Apache-2.0
#include <format>
#include <utility>

#include <frontend/prompt/PromptFeed.hpp>

namespace endo::frontend
{

std::optional<std::string> PromptFeed::next()
{
    if (!_line)
    {
        auto const state = _isAtEnd ? std::exchange(_state, State::Empty) : State::Empty;
        return state == State::Incomplete || state == State::Open ? std::optional { std::exchange(_text, {}) }
                                                                  : std::nullopt;
    }
    auto const canEnd = _state == State::Open || _state == State::Refused;
    if (canEnd && !_frontEnd->goesOnWith(_text, *_line))
    {
        auto text = std::exchange(_text, {});
        if (std::exchange(_state, State::Empty) == State::Open)
            return text; // The line is read when this has run.
    }

    auto const line = *std::exchange(_line, std::nullopt);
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
        case InputStatus::Faulty: _state = State::Refused; return _text;
        case InputStatus::Ready: break;
    }
    _state = State::Empty;
    return std::exchange(_text, {});
}

} // namespace endo::frontend
