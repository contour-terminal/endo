// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <shell/ui/LineLanguage.hpp>

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/Analysis.hpp>
#include <frontend/Diagnostic.hpp>
#include <frontend/prompt/PromptScope.hpp>
#include <frontend/prompt/PromptTypes.hpp>
#include <frontend/prompt/PromptView.hpp>
#include <ide/CompletionSpot.hpp>

/// @file StrictLineLanguage.hpp
/// The strict language for the prompt: colours, mistakes, explanations and completion while typing.

namespace endo::frontend
{
class Catalogue;
}

namespace endo::engine
{

/// What the front end sees in a line while it is typed, see frontend::PromptView.
struct LineLook
{
    frontend::InputStatus status {};               ///< What can be done with the line.
    std::vector<frontend::Diagnostic> diagnostics; ///< What is wrong or suspicious.
    std::vector<frontend::Highlight> highlights;   ///< How it is shown, in order, without overlaps.
};

/// What reads a line while it is typed: the front end, or a stand-in for tests. Changes nothing.
class LineReader
{
  public:
    LineReader() = default;
    LineReader(LineReader const&) = delete;
    LineReader(LineReader&&) = delete;
    LineReader& operator=(LineReader const&) = delete;
    LineReader& operator=(LineReader&&) = delete;
    virtual ~LineReader() = default;

    /// @param text The line.
    /// @return What it looks like.
    [[nodiscard]] virtual LineLook look(std::string_view text) = 0;

    /// @param text The line.
    /// @param position A place in it.
    /// @return The part of the line around the place, with the places of the whole line; nothing if there is
    ///         no part.
    [[nodiscard]] virtual std::optional<frontend::Analysis> examine(std::string text,
                                                                    frontend::SourcePosition position) = 0;

    /// @return The names that earlier commands and session files have defined, see frontend::PromptScope.
    [[nodiscard]] virtual std::vector<frontend::VisibleName> names() = 0;

    /// @param folder A folder as in an `import`; empty for the top.
    /// @return The modules in it.
    [[nodiscard]] virtual std::vector<std::string> modulesIn(std::string_view folder) = 0;
};

/// What candidates are looked for.
enum class Purpose : uint8_t
{
    List,       ///< The user has asked for them.
    Suggestion, ///< The grey text, while the user types on. No function of the user runs for it.
};

/// What the shell knows about commands, and no source does.
class CommandWords
{
  public:
    CommandWords() = default;
    CommandWords(CommandWords const&) = delete;
    CommandWords(CommandWords&&) = delete;
    CommandWords& operator=(CommandWords const&) = delete;
    CommandWords& operator=(CommandWords&&) = delete;
    virtual ~CommandWords() = default;

    /// @param spot A place of the kind Program, Argument, Path or Variable.
    /// @param text The line.
    /// @param cursor The byte offset of the place.
    /// @param purpose What they are for.
    /// @return Programs, files, options, variables and what functions of the user offer; each replaces the
    ///         whole word.
    [[nodiscard]] virtual std::vector<core::tui::completer::CompletionItem> complete(
        ide::CompletionSpot const& spot, std::string_view text, std::size_t cursor, Purpose purpose) = 0;

    /// @param text The start of a line.
    /// @return An earlier line that starts with it and is longer, or nothing.
    [[nodiscard]] virtual std::optional<std::string> earlierLine(std::string_view text) = 0;

    /// @return What went wrong in functions of the user, once.
    [[nodiscard]] virtual std::vector<std::string> takeErrors() = 0;
};

/// The strict language of the line that is being typed.
class StrictLineLanguage final: public LineLanguage
{
  public:
    /// @param reader Reads the line; must outlive this object.
    /// @param catalogue The built-in functions, the same as those of the reader; must outlive this object.
    /// @param words Knows programs and files; must outlive this object.
    StrictLineLanguage(LineReader& reader, frontend::Catalogue const& catalogue, CommandWords& words) noexcept
        :
        _reader { reader }, _catalogue { catalogue }, _words { words }
    {
    }

    [[nodiscard]] std::vector<core::tui::HighlightCategory> coloursOf(std::string_view text) override;
    [[nodiscard]] std::vector<LineMistake> mistakesIn(std::string const& text) override;

    [[nodiscard]] bool isIncomplete(std::string const& text) override
    {
        // An empty line ends an open block.
        auto const status = _reader.look(text).status;
        return status == frontend::InputStatus::Incomplete || status == frontend::InputStatus::Open;
    }

    [[nodiscard]] std::optional<std::string> describe(std::string const& text, TextPlace place) override;

    [[nodiscard]] bool canComplete() const override { return true; }

    [[nodiscard]] std::vector<core::tui::completer::CompletionItem> complete(std::string_view text,
                                                                             std::size_t cursor) override;
    [[nodiscard]] std::optional<std::string> suggest(std::string_view text, std::size_t cursor) override;
    [[nodiscard]] std::string wordBefore(std::string_view text, std::size_t cursor) override;
    [[nodiscard]] EditedLine inserted(std::string_view text,
                                      std::size_t cursor,
                                      std::string_view candidate) override;

    [[nodiscard]] std::set<std::string> const& builtinCommandNames() const override;

    [[nodiscard]] std::vector<std::string> takeCompletionErrors() override { return _words.takeErrors(); }

  private:
    /// A place that was looked at.
    struct Found
    {
        std::string text;         ///< The line.
        std::size_t cursor = 0;   ///< The place in it.
        ide::CompletionSpot spot; ///< What it is.
    };

    /// @param analysis What the place was found in, see find().
    /// @return What fits at the last place that find() has looked at, the best first.
    [[nodiscard]] std::vector<core::tui::completer::CompletionItem> candidatesIn(
        frontend::Analysis const& analysis, std::string_view text, std::size_t cursor, Purpose purpose);

    /// Finds out what a place is, and remembers it.
    /// @return What the place was found in.
    [[nodiscard]] std::optional<frontend::Analysis> find(std::string_view text, std::size_t cursor);

    /// @return What the place is. The last one is remembered, since the prompt asks several times.
    [[nodiscard]] ide::CompletionSpot const& spotAt(std::string_view text, std::size_t cursor);

    LineReader& _reader;
    frontend::Catalogue const& _catalogue;
    CommandWords& _words;
    std::optional<Found> _found; ///< The last place.
};

} // namespace endo::engine
