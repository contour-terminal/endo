// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <platform/Streams.hpp>

/// @file ValueDisplay.hpp
/// How the prompt shows the value of a bare expression. The shell formats all its tables from the structs
/// here.

namespace endo::runtime
{

/// What the values of a column are.
enum class ColumnKind : uint8_t
{
    Text,   ///< Also everything that is none of the others.
    Number, ///< An integer or a float.
    Size,   ///< A Size, as `42 B` or `1.5 KB`.
    Time,   ///< A DateTime, as `2026-04-15 23:30:00`.
    Mode,   ///< A FileMode, as `rwxr-xr-x`.
    Bool,   ///< `true` or `false`.
};

/// A column of a table.
struct TableColumn
{
    std::string name;                   ///< The name of the field; `1`, `2` and so on for a tuple.
    ColumnKind kind = ColumnKind::Text; ///< What is in it.
    bool operator==(TableColumn const&) const = default;
};

/// What a row of a listing of files needs besides its cells.
struct TableFile
{
    std::string path;         ///< The absolute path; can be empty.
    std::string target;       ///< Where a symbolic link leads; can be empty.
    bool isDirectory = false; ///< Whether it is a directory.
    bool isSymlink = false;   ///< Whether it is a symbolic link.
    int64_t mode = 0;         ///< The permission bits.
};

/// A row of a table.
struct TableRow
{
    /// One for each column, in UTF-8: a string as it is and without quotes, a float with one digit behind the
    /// point, everything else as `println` prints it inside other values.
    std::vector<std::string> cells;
    std::optional<TableFile> file = std::nullopt; ///< In every row of a list of `FileInfo`, else in none.
};

/// A list of records or tuples. It can have no rows, but it always has its columns.
struct Table
{
    std::vector<TableColumn> columns; ///< The fields, in their order. Of a `FileInfo` only the first four.
    std::vector<TableRow> rows;       ///< The elements.
};

/// Shows values of the prompt. Called on the thread of the session while a program runs, after Host::flush().
/// What it writes goes where the host writes to. Must not throw or run anything in that session.
class ValueDisplay
{
  public:
    ValueDisplay() = default;
    ValueDisplay(ValueDisplay const&) = delete;
    ValueDisplay(ValueDisplay&&) = delete;
    ValueDisplay& operator=(ValueDisplay const&) = delete;
    ValueDisplay& operator=(ValueDisplay&&) = delete;
    virtual ~ValueDisplay() = default;

    /// Shows a list of records or tuples.
    /// @param table The list.
    /// @return As Host::write().
    [[nodiscard]] virtual platform::WriteResult table(Table const& table) noexcept = 0;

    /// Shows a value of the type `Markdown`.
    /// @param content Its text.
    /// @return As Host::write().
    [[nodiscard]] virtual platform::WriteResult markdown(std::string_view content) noexcept = 0;

    /// What the prompt adds to a time in what it shows, so that a person reads it as their clock has it.
    /// @param epoch The time, in seconds since the start of 1970.
    /// @return The seconds that the reader's clock is ahead of UTC at that time; 0 if what is shown is read
    /// by no person, as in a file or a pipe.
    [[nodiscard]] virtual int64_t zoneOffset(int64_t epoch) noexcept
    {
        static_cast<void>(epoch);
        return 0;
    }

    /// Shows any other value.
    /// @param text The value as text, without a line end; a string is in quotes.
    /// @return As Host::write().
    [[nodiscard]] virtual platform::WriteResult text(std::string_view text) noexcept = 0;
};

} // namespace endo::runtime
