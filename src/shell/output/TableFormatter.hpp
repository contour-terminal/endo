// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file TableFormatter.hpp
/// @brief Shows a list of records as a table. Knows only plain data, so whatever has records can use it.

#include <cstdint>
#include <string>

#include <runtime/ValueDisplay.hpp>

namespace endo
{

/// The tables are those that the runtime of the language hands out, see runtime/ValueDisplay.hpp. That file
/// has only plain data and needs nothing else of the runtime.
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
///   size and permissions as runtime::ColumnKind says.
/// - For a listing of files, TableRow::file in every row. The first column is then the name, as it is on the
///   disk: the slash of a directory, the target of a link, icon, color and link are added here.
///
/// The kind of a column decides how it looks, not how a value is written: numbers and sizes are aligned to
/// the right, sizes by the end of the unit, and the letters of permissions have colors.
using runtime::ColumnKind;
using runtime::Table;
using runtime::TableColumn;
using runtime::TableFile;
using runtime::TableRow;

/// @param table A table.
/// @return Whether it is a listing of files.
[[nodiscard]] inline bool hasFiles(Table const& table)
{
    return !table.rows.empty() && table.rows.front().file.has_value();
}

/// Table rendering style.
enum class TableStyle : uint8_t
{
    Bordered, ///< Full Unicode box-drawing borders (default for terminals)
    Compact,  ///< Header underline only, space-separated columns
    Plain,    ///< No borders or escape sequences (for pipes/non-terminal)
};

/// What happens to characters of a table that a terminal would obey instead of showing them.
enum class ControlCharacters : uint8_t
{
    Keep,    ///< For a pipe or file: the text as it is.
    Replace, ///< For a terminal: see frontend::printable().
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
    ControlCharacters controls = ControlCharacters::Keep; ///< For the names of the columns and the cells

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
