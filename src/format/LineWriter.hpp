// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <format/FormatConfig.hpp>
#include <frontend/SourcePosition.hpp>
#include <frontend/syntax/Syntax.hpp>

namespace endo::format
{

/// Writes the lines of the result and puts the comments of the source between them.
///
/// A comment is written when the text behind it is reached, see commentsBefore(). One that stood behind code
/// is put at the end of a line, so it can never comment out code.
///
/// In a trial (see begin()), the text has to stay on one line. Whatever would need a second one, a comment
/// included, makes the trial fail.
class LineWriter
{
  public:
    /// What a trial restores if it fails.
    struct Trial
    {
        std::string line; ///< The current line.
        std::size_t next; ///< The first comment that has not been written.
        bool wasTrying;   ///< Whether a trial was going on.
        bool hadFailed;   ///< Whether that one had failed.
    };

    /// @param source The source; must outlive the writer.
    /// @param comments Its comments, in order; must outlive the writer.
    /// @param config How to indent.
    LineWriter(frontend::SourceLines const& source,
               std::vector<frontend::syntax::Comment> const& comments,
               FormatConfig const& config):
        _source { source }, _comments { comments }, _config { config }
    {
    }

    /// Appends text to the current line, which is indented first if it is empty.
    void write(std::string_view text);

    /// Ends the current line, if anything stands on it.
    void newline();

    /// Writes a bracket that closes something, on a new line if a comment waits for the end of this one.
    void closer(std::string_view text);

    /// Writes the comments on lines of their own that follow a place, with nothing but white space and
    /// comments between, and are indented at least to a column.
    /// @param offset The place, in bytes.
    /// @param column The column, counted from 1.
    void commentsBelow(std::size_t offset, uint32_t column);

    /// @return Whether commentsBelow() with these arguments would write a comment.
    [[nodiscard]] bool hasCommentBelow(std::size_t offset, uint32_t column) const;

    /// Puts an empty line in front of the current line, which has to be empty.
    void blankLine();

    /// Indents the lines that are started from now on by one level more.
    void indent() noexcept { ++_level; }

    /// Takes back one indent().
    void dedent() noexcept { --_level; }

    /// Writes the comments that stand in front of a place of the source.
    /// @param offset The place, in bytes.
    void commentsBefore(std::size_t offset);

    /// Writes the comments that stand behind a part of the source on its last line, so that they stay behind
    /// it although something else follows on the current line.
    /// @param offset The end of the part, in bytes.
    void commentsBehind(std::size_t offset);

    /// @return Whether a comment that has not been written yet starts between two places.
    [[nodiscard]] bool hasCommentBetween(std::size_t first, std::size_t last) const;

    /// @return The next comment to write, or null.
    [[nodiscard]] frontend::syntax::Comment const* nextComment() const noexcept;

    /// Counts the comments up to a place as written, for a part of the source that is copied.
    void skipComments(std::size_t offset);

    /// Copies the comments on lines of their own that follow a place, as far as they are indented to a
    /// column, each with its lines as they are.
    /// @param offset The place, in bytes.
    /// @param column The column, counted from 1.
    void copyCommentsBelow(std::size_t offset, uint32_t column);

    /// Adds a whole line as it is.
    void addLine(std::string line);

    /// @return What the current line starts with, at this level.
    [[nodiscard]] std::string indentation() const;

    /// @return Whether nothing stands on the current line.
    [[nodiscard]] bool atLineStart() const noexcept { return _line.empty(); }

    /// @return The width of the current line, in code points.
    [[nodiscard]] std::size_t column() const noexcept;

    /// Starts a trial.
    [[nodiscard]] Trial begin();

    /// Ends a trial, and takes back what was written since begin() if it failed or is too wide.
    /// @return Whether what was written is kept.
    [[nodiscard]] bool commit(Trial trial, bool unlimited = false);

    /// @return Whether a trial is going on.
    [[nodiscard]] bool isTrying() const noexcept { return _isTrying; }

    /// Makes the trial that is going on fail.
    void fail() noexcept { _failed = true; }

    /// @return The number of lines that have been ended.
    [[nodiscard]] std::size_t lineCount() const noexcept { return _lines.size(); }

    /// Puts an empty line in front of the line with this number, unless one is there already.
    void separateAt(std::size_t line);

    /// @return All lines, after the comments that are left.
    [[nodiscard]] std::string finish();

  private:
    [[nodiscard]] std::size_t offsetOf(frontend::syntax::Comment const& comment) const;
    void writeOwnLine(std::string_view text);
    void writeBehind(std::string_view text);

    frontend::SourceLines const& _source;
    std::vector<frontend::syntax::Comment> const& _comments;
    FormatConfig const& _config;
    std::vector<std::string> _lines;
    std::string _line;
    std::vector<std::string> _behind; ///< Comments to put behind the current line.
    bool _lastHasComment = false;     ///< Whether the last of _lines ends with a comment.
    std::size_t _next = 0;            ///< The first comment that has not been written.
    uint32_t _level = 0;
    bool _isTrying = false;
    bool _failed = false;
};

} // namespace endo::format
