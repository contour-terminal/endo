// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <utility>

#include <frontend/prompt/Prompt.hpp>

namespace endo::frontend
{

/// Puts together the lines that belong together, for input that comes line by line and without a person who
/// ends a block, such as standard input. Of a block with a mistake, no line runs on its own.
///
/// After add() and after end(), call next() until it returns nothing, and run each text before the next call:
/// how a line is read depends on what the one before it has defined.
///
/// A text whose last line is indented waits for the line behind it. All others are there at once, so that the
/// commands in them can read what follows.
class PromptFeed
{
  public:
    /// @param frontEnd Reads the lines; must outlive this object.
    explicit PromptFeed(PromptFrontEnd const& frontEnd) noexcept: _frontEnd { &frontEnd } {}

    /// Adds a line.
    /// @param line The line, without its line break.
    void add(std::string line) { _line = std::move(line); }

    /// Says that no line follows.
    void end() noexcept { _isAtEnd = true; }

    /// @return A text for PromptFrontEnd::readLine(), or nothing if more lines are needed. At the end, the
    ///         last text can be incomplete.
    [[nodiscard]] std::optional<std::string> next();

  private:
    /// What the text so far waits for.
    enum class State : uint8_t
    {
        Empty,      ///< There is no text.
        Incomplete, ///< More text is needed.
        Open,       ///< The next line can belong to it.
        Refused,    ///< It is faulty and was given out. What belongs to it is dropped.
    };

    PromptFrontEnd const* _frontEnd;  ///< Never null.
    std::string _text;                ///< The lines so far that belong together.
    State _state {};                  ///< What they wait for.
    std::optional<std::string> _line; ///< The newest line, if it is not in the text yet.
    bool _isAtEnd = false;            ///< Whether no line follows.
};

} // namespace endo::frontend
