// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

#include <frontend/prompt/Prompt.hpp>

namespace endo::frontend
{

/// A text for PromptFrontEnd::readLine(). At the end of the input, the last one can be incomplete.
struct FeedText
{
    std::string text;
};

/// Which lines did not run since they belong to a refused one, and why. It has to be shown, since nothing may
/// be dropped in silence. The lines are counted from the first one that was added.
struct FeedNotice
{
    std::string message;
};

/// What comes next.
using FeedItem = std::variant<FeedText, FeedNotice>;

/// Puts together the lines that belong together, for input that comes line by line and without a person who
/// ends a block, such as standard input. Of a block with a mistake, no line runs on its own.
///
/// After add() and after end(), call next() until it returns nothing, and handle each item before the next
/// call: how a line is read depends on what the one before it has defined.
///
/// A text whose last line is indented waits for the line behind it. All others are there at once, so that the
/// commands in them can read what follows.
class PromptFeed
{
  public:
    /// @param reader Tells what the lines are; must outlive this object.
    explicit PromptFeed(PromptTextReader const& reader) noexcept: _reader { &reader } {}

    /// Adds a line.
    /// @param line The line, without its line break.
    void add(std::string line)
    {
        _line = std::move(line);
        ++_lineCount;
    }

    /// Says that no line follows.
    void end() noexcept { _isAtEnd = true; }

    /// @return A text to run or a notice to show, or nothing if more lines are needed.
    [[nodiscard]] std::optional<FeedItem> next();

  private:
    /// What the text so far waits for.
    enum class State : uint8_t
    {
        Empty,      ///< There is no text.
        Incomplete, ///< More text is needed.
        Open,       ///< The next line can belong to it.
        Refused,    ///< It is faulty and was given out. What belongs to it is dropped.
    };

    void refuse(std::span<Diagnostic const> diagnostics);
    [[nodiscard]] bool isEndedBefore(std::string const& line) const;
    [[nodiscard]] std::optional<FeedItem> endRefused();
    [[nodiscard]] bool canEndText(std::string_view line) const;
    void noteRefusedHereDocument();

    PromptTextReader const* _reader; ///< Never null.
    std::string _text;               ///< The lines so far that belong together.
    State _state {};                 ///< What they wait for.
    /// If the text ends in a here-document, also in that of a refused line: all words that can end it. Else
    /// empty.
    std::set<std::string, std::less<>> _endWords;
    std::optional<std::string> _line; ///< The newest line, if it is not in the text yet.
    bool _isAtEnd = false;            ///< Whether no line follows.
    std::size_t _lineCount = 0;       ///< How many lines were added.
    std::size_t _firstLine = 0;       ///< The number of the first line of the text.
    std::size_t _shownLines = 0;      ///< How many lines of a refused text its message is about.
};

} // namespace endo::frontend
