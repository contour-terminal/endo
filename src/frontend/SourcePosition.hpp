// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <compare>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/Diagnostic.hpp>

namespace endo::frontend
{

/// A place between two characters: the one in front of the character with this line and column. It counts as
/// SourceRange does: lines and columns from 1, and a column is one Unicode code point.
struct SourcePosition
{
    uint32_t line = 1; ///< Counted from 1.
    uint32_t column =
        1; ///< Counted from 1, in code points; one past the last character is the end of a line.
    auto operator<=>(SourcePosition const&) const = default;
};

/// @return The place where a range starts.
[[nodiscard]] constexpr SourcePosition startOf(SourceRange const& range) noexcept
{
    return { .line = range.line, .column = range.column };
}

/// @return The place behind the last character of a range.
[[nodiscard]] constexpr SourcePosition endOf(SourceRange const& range) noexcept
{
    return { .line = range.endLine, .column = range.endColumn };
}

/// @return The number of columns that a text takes.
[[nodiscard]] uint32_t columnsOf(std::string_view text) noexcept;

/// @param range A part of a source that starts with a name.
/// @param name The name.
/// @return Where the name stands.
[[nodiscard]] SourceRange nameAtStart(SourceRange const& range, std::string_view name) noexcept;

/// The same place as the language server protocol counts it.
struct Utf16Position
{
    uint32_t line = 0;      ///< Counted from 0.
    uint32_t character = 0; ///< Counted from 0, in UTF-16 units: a code point above U+FFFF is two.
    auto operator<=>(Utf16Position const&) const = default;
};

/// Converts places in a text between the ways to count them.
///
/// Every place gives a result: one behind the end of a line is the end of that line, one behind the last line
/// is the end of the text, and one inside of a character is in front of it. The end of a line is in front of
/// its CR, if it has one. A byte order mark at the start of the text belongs to no column, but it has bytes
/// and is one UTF-16 unit.
class SourceLines
{
  public:
    /// @param source The text. A copy is kept.
    explicit SourceLines(std::string source);

    /// @return The text.
    [[nodiscard]] std::string const& source() const noexcept { return _source; }

    /// @return The number of bytes in front of a place.
    [[nodiscard]] std::size_t offsetOf(SourcePosition position) const;

    /// @param offset A number of bytes.
    /// @return The place behind so many bytes.
    [[nodiscard]] SourcePosition positionAt(std::size_t offset) const;

    [[nodiscard]] Utf16Position toUtf16(SourcePosition position) const;
    [[nodiscard]] SourcePosition fromUtf16(Utf16Position position) const;

    /// @param line A line, counted from 1.
    /// @return Its text without its end; empty if there is no such line.
    [[nodiscard]] std::string_view line(uint32_t line) const noexcept;

  private:
    std::string _source;
    std::vector<std::size_t>
        _starts; ///< Where each line starts, in bytes. The first is behind the byte order mark.
};

} // namespace endo::frontend
