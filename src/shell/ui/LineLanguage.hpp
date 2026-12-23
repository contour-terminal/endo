// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/tui/GenericSyntaxHighlighter.hpp>
#include <core/tui/completer/Completer.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

/// @file LineLanguage.hpp
/// What the prompt has to know about the language of the line that is being typed.

namespace endo
{

/// @brief A place in a line of the prompt, which can have several lines of text.
struct TextPlace
{
    int line = 0;      ///< The line, from 0.
    int character = 0; ///< The code point in it, from 0. Can be behind its end.
};

/// @brief How bad a mistake is.
enum class MistakeSeverity : uint8_t
{
    Note,    ///< Only shown when the mouse is on it.
    Warning, ///< Underlined.
    Error,   ///< Underlined.
};

/// @brief Something that is wrong or suspicious in a line.
struct LineMistake
{
    TextPlace start;                      ///< Where it starts.
    TextPlace end;                        ///< The place behind it.
    MistakeSeverity severity {};          ///< How bad it is.
    std::string message;                  ///< What it is.
    std::vector<std::string> suggestions; ///< What can be done; often empty.
};

/// @brief A line, and where the user goes on in it.
struct EditedLine
{
    std::string text;       ///< The line.
    std::size_t cursor = 0; ///< The byte offset of the cursor.
};

/// @brief Knows the language of the line that is being typed. The prompt itself knows only text.
///
/// Each engine has its own.
class LineLanguage
{
  public:
    LineLanguage() = default;
    LineLanguage(LineLanguage const&) = delete;
    LineLanguage(LineLanguage&&) = delete;
    LineLanguage& operator=(LineLanguage const&) = delete;
    LineLanguage& operator=(LineLanguage&&) = delete;
    virtual ~LineLanguage() = default;

    /// @brief Finds out how a line is coloured.
    /// @param text The line.
    /// @return One entry for each grapheme cluster.
    [[nodiscard]] virtual std::vector<core::tui::HighlightCategory> coloursOf(std::string_view text) = 0;

    /// @brief Finds what is wrong in a line.
    /// @param text The line.
    /// @return The mistakes, in order. None for a line that is only not complete yet.
    [[nodiscard]] virtual std::vector<LineMistake> mistakesIn(std::string const& text) = 0;

    /// @brief Tells whether Enter goes on with the line instead of running it.
    /// @param text The line.
    /// @return Whether more text is needed, as behind `let x =`.
    [[nodiscard]] virtual bool isIncomplete(std::string const& text) = 0;

    /// @brief Describes what stands at a place.
    /// @param text The line.
    /// @param place The place.
    /// @return Markdown, or nothing.
    [[nodiscard]] virtual std::optional<std::string> describe(std::string const& text, TextPlace place) = 0;

    /// @return Whether complete(), suggest(), wordBefore() and inserted() can be used.
    [[nodiscard]] virtual bool canComplete() const = 0;

    /// @brief Finds what fits at the cursor.
    /// @param text The line.
    /// @param cursor The byte offset of the cursor.
    /// @return The candidates, the best first.
    [[nodiscard]] virtual std::vector<core::tui::completer::CompletionItem> complete(std::string_view text,
                                                                                     std::size_t cursor) = 0;

    /// @brief Finds the text that is shown in grey behind the cursor.
    /// @param text The line.
    /// @param cursor The byte offset of the cursor.
    /// @return What would follow the cursor, or nothing.
    [[nodiscard]] virtual std::optional<std::string> suggest(std::string_view text, std::size_t cursor) = 0;

    /// @brief Finds the start of the word that complete() completes.
    /// @param text The line.
    /// @param cursor The byte offset of the cursor.
    /// @return What of the word stands in front of the cursor, as candidates write it, so without quotes.
    [[nodiscard]] virtual std::string wordBefore(std::string_view text, std::size_t cursor) = 0;

    /// @brief Puts a candidate into a line, in place of the word at the cursor, with quotes where needed.
    /// @param text The line.
    /// @param cursor The byte offset of the cursor.
    /// @param candidate The text of the candidate, or the start that several have in common.
    /// @return The new line, with the cursor behind the candidate, or in it if it is a folder in closed
    /// quotes.
    ///         The old one if the candidate cannot be written there.
    [[nodiscard]] virtual EditedLine inserted(std::string_view text,
                                              std::size_t cursor,
                                              std::string_view candidate) = 0;

    /// @return The names of the built-in commands, and of what else can stand in their place.
    [[nodiscard]] virtual std::set<std::string> const& builtinCommandNames() const = 0;

    /// @return What went wrong in functions of the user that complete() called, once.
    [[nodiscard]] virtual std::vector<std::string> takeCompletionErrors() = 0;
};

} // namespace endo
