// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file TableFormatter.hpp
/// @brief Shows a list of records as a table. Knows only plain data, so whatever has records can use it.

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace endo
{

/// What the values of a column are. Decides how the column looks, not how a value is written.
enum class ColumnKind : uint8_t
{
    Text,   ///< Also everything that is none of the others.
    Number, ///< Aligned to the right, also with a fraction.
    Size,   ///< A size with its unit, as `42 B` or `1.5 KB`. Aligned to the right by the end of the unit.
    Time,   ///< A date, a time or both.
    Mode,   ///< Permissions of a file, as `rwxr-xr-x`. Each letter has a color.
    Bool,   ///< `true` or `false`.
};

/// A column of a table.
struct TableColumn
{
    std::string name;                   ///< The header.
    ColumnKind kind = ColumnKind::Text; ///< What is in it.
};

/// What a row of a listing of files needs besides its cells: for the icon, the color and the link.
struct TableFile
{
    std::string path;         ///< The absolute path, for the link. Without one, the name is not linked.
    std::string target;       ///< Where a symbolic link leads; shown behind the name. Can be empty.
    bool isDirectory = false; ///< Gets a slash behind the name.
    bool isSymlink = false;   ///< Decides the look before all others.
    int64_t mode = 0;         ///< The permission bits. A file that can be executed has a look of its own.
};

/// A row of a table.
struct TableRow
{
    std::vector<std::string> cells;               ///< One for each column.
    std::optional<TableFile> file = std::nullopt; ///< Only in a listing of files, and there in every row.
};

/// A list of records as plain data.
///
/// Whoever makes one from the values of a language delivers:
///
/// - The columns, in the order in which they are shown. Fields that are not shown, such as the path of a
/// file,
///   have none. A tuple has the columns `1`, `2` and so on. All records have the same type, so the first one
///   is enough to know the kinds.
/// - The cells as UTF-8 and without escape sequences, neither padded nor shortened: a text as it is and
/// without
///   quotes, a number with a fraction with one digit behind the point, a time as `2026-04-15 23:30:00`, a
///   size and permissions as ColumnKind says.
/// - For a listing of files, TableRow::file in every row. The first column is then the name, as it is on the
///   disk: the slash of a directory, the target of a link, icon, color and link are added here.
///
/// A list without records needs neither columns nor rows.
struct Table
{
    std::vector<TableColumn> columns;
    std::vector<TableRow> rows;

    /// @return Whether this is a listing of files.
    [[nodiscard]] bool hasFiles() const { return !rows.empty() && rows.front().file.has_value(); }
};

/// Table rendering style.
enum class TableStyle : uint8_t
{
    Bordered, ///< Full Unicode box-drawing borders (default for terminals)
    Compact,  ///< Header underline only, space-separated columns
    Plain,    ///< No borders or escape sequences (for pipes/non-terminal)
};

/// Configuration for table rendering.
struct TableConfig
{
    TableStyle style = TableStyle::Bordered; ///< Table style
    bool useColor = true;                    ///< Emit SGR escape sequences
    bool showIcons = true;                   ///< Show file type icons (only when useColor is true)
    bool showDirectorySlash = true;          ///< Append trailing '/' to directory names
    int maxColumnWidth = 40;                 ///< Max width per column
    int terminalWidth = 0;                   ///< Terminal width in columns (0 = no constraint)
    int autoGrowColumn = -1;                 ///< Column index exempt from maxColumnWidth (-1 = none)

    /// Wrap file names in OSC 8 hyperlinks to the file they name. Deliberately independent of
    /// useColor: clickability is a terminal capability, not a styling preference, so disabling
    /// colors or icons must not disable it. Defaults to off so only callers that know their
    /// output reaches a terminal opt in.
    bool useHyperlinks = false;

    /// Authority for the `file://` URIs, normally core::platform::hostName(). Passed in rather than
    /// queried so this formatter performs no OS access of its own.
    std::string uriHost;
};

/// Formats a table.
///
/// @param table  The table
/// @param config  Table rendering configuration
/// @return Formatted table string (includes trailing newline); `[]` if there are no records
[[nodiscard]] std::string formatTable(Table const& table, TableConfig const& config = {});

} // namespace endo
