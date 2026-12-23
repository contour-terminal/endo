// SPDX-License-Identifier: Apache-2.0
#include "TableFormatter.hpp"

#include <core/platform/FileUri.hpp>
#include <core/tui/Box.hpp>
#include <core/tui/TerminalProtocols.hpp>

#include <algorithm>
#include <numeric>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "FileTypeStyle.hpp"
#include <frontend/Diagnostic.hpp>

namespace endo
{

namespace
{
    /// Returns the display width (visual columns) of a UTF-8 string.
    int displayWidth(std::string const& str)
    {
        auto width = 0;
        for (size_t i = 0; i < str.size();)
        {
            auto const byte = static_cast<unsigned char>(str[i]);
            if (byte < 0x80)
            {
                ++width;
                i += 1;
            } // ASCII
            else if (byte < 0xC0)
            {
                i += 1;
            } // continuation byte (skip)
            else if (byte < 0xE0)
            {
                ++width;
                i += 2;
            } // 2-byte sequence
            else if (byte < 0xF0)
            {
                ++width;
                i += 3;
            } // 3-byte sequence (includes …)
            else
            {
                width += 2;
                i += 4;
            } // 4-byte sequence (emoji, typically 2 cols)
        }
        return width;
    }

    /// Truncates a string to a maximum display width, adding ellipsis if needed.
    std::string truncate(std::string const& str, int maxWidth)
    {
        if (maxWidth <= 0 || displayWidth(str) <= maxWidth)
            return str;
        if (maxWidth <= 3)
            return str.substr(0, static_cast<size_t>(maxWidth));
        // Take maxWidth-1 characters (assuming ASCII prefix) and append ellipsis
        return str.substr(0, static_cast<size_t>(maxWidth - 1)) + "\u2026"; // …
    }

    /// Pads a string to a given display width with trailing spaces (left-aligned).
    std::string padRight(std::string const& str, int width)
    {
        auto const dw = displayWidth(str);
        if (dw >= width)
            return str;
        return str + std::string(static_cast<size_t>(width - dw), ' ');
    }

    /// Pads a string to a given display width with leading spaces (right-aligned).
    std::string padLeft(std::string const& str, int width)
    {
        auto const dw = displayWidth(str);
        if (dw >= width)
            return str;
        return std::string(static_cast<size_t>(width - dw), ' ') + str;
    }

    /// Returns true if the values of a column are right-aligned.
    bool isRightAligned(ColumnKind kind)
    {
        return kind == ColumnKind::Number || kind == ColumnKind::Size;
    }

    /// Pads a cell string according to the column's alignment.
    std::string padCell(std::string const& str, int width, ColumnKind kind)
    {
        return isRightAligned(kind) ? padLeft(str, width) : padRight(str, width);
    }

    /// Appends @p count copies of @p text.
    void appendRepeated(std::string& out, std::string_view text, int count)
    {
        for ([[maybe_unused]] auto const each: std::views::iota(0, std::max(count, 0)))
            out += text;
    }

    /// The escape sequences around the parts of a table that are not cells; empty without colors.
    struct Emphasis
    {
        std::string_view dim;
        std::string_view bold;
        std::string_view reset;
    };

    /// Lays out one table and renders it.
    class TableRenderer
    {
      public:
        /// Both have to outlive this object. The table has at least one column and one row.
        TableRenderer(Table const& table, TableConfig const& config):
            _table { &table },
            _config { &config },
            _decoratesFiles { hasFiles(table) && config.useColor },
            _showsIcons { _decoratesFiles && config.showIcons },
            // Kept separate from _decoratesFiles, which conflates terminal-ness, SGR and icons: turning
            // icons or colors off must not cost the user clickable names. Plain style pads inline and
            // never reaches renderDataCell(), so excluding it here only skips the wasted URI building.
            _linksFiles { hasFiles(table) && config.useHyperlinks && config.style != TableStyle::Plain },
            _emphasis { config.useColor ? Emphasis { .dim = "\033[2m", .bold = "\033[1m", .reset = "\033[0m" }
                                        : Emphasis {} }
        {
            prepareCells();
            measureColumns();
            shrinkToTerminal();
            fitAutoGrowColumn();
        }

        [[nodiscard]] std::string render() const
        {
            switch (_config->style)
            {
                case TableStyle::Bordered: return renderBordered();
                case TableStyle::Compact: return renderCompact();
                case TableStyle::Plain: break;
            }
            return renderPlain();
        }

      private:
        static constexpr auto IconWidth = 2; ///< 1 glyph (1 cell) + 1 space

        /// @return The numbers of all columns.
        [[nodiscard]] auto columns() const { return std::views::iota(size_t { 0 }, _table->columns.size()); }

        /// @return A text of the table as it may be shown.
        [[nodiscard]] std::string shown(std::string const& text) const
        {
            return _config->controls == ControlCharacters::Replace ? frontend::printable(text) : text;
        }

        /// @return How much wider than its text a cell is.
        [[nodiscard]] int iconWidth(size_t column) const
        {
            return _showsIcons && column == 0 ? IconWidth : 0;
        }

        [[nodiscard]] bool isAutoGrown(size_t column) const
        {
            return std::cmp_equal(column, _config->autoGrowColumn);
        }

        /// Makes the texts of the cells as they are shown, but not padded.
        void prepareCells()
        {
            for (auto const& column: _table->columns)
                _names.push_back(shown(column.name));
            _cells.reserve(_table->rows.size());
            for (auto const& row: _table->rows)
            {
                auto& cells = _cells.emplace_back();
                cells.reserve(row.cells.size());
                for (auto const column: columns())
                {
                    auto cell = row.cells[column];
                    // Pad bare "B" suffix to match 2-char unit suffixes (KB, MB, …) for right-alignment
                    if (_table->columns[column].kind == ColumnKind::Size && cell.ends_with(" B"))
                        cell += ' ';
                    if (column == 0 && row.file)
                        cell += suffixOf(*row.file);
                    cell = shown(cell);
                    cells.push_back(isAutoGrown(column) ? std::move(cell)
                                                        : truncate(cell, _config->maxColumnWidth));
                }
            }
        }

        /// @return What stands behind the name of a file.
        [[nodiscard]] std::string suffixOf(TableFile const& file) const
        {
            auto suffix = std::string { _config->showDirectorySlash && file.isDirectory ? "/" : "" };
            // Append the symlink target to the name cell ("name -> target"), GNU ls -l style.
            if (file.isSymlink && !file.target.empty())
                suffix += " -> " + file.target;
            return suffix;
        }

        void measureColumns()
        {
            for (auto const column: columns())
            {
                auto width = static_cast<int>(_names[column].size());
                for (auto const& cells: _cells)
                    width = std::max(width, displayWidth(cells[column]));
                width += iconWidth(column);
                // Cap column widths at maxColumnWidth (auto-grow column is exempt)
                _widths.push_back(isAutoGrown(column) ? width : std::min(width, _config->maxColumnWidth));
            }
        }

        /// @return The width of everything between and around the columns.
        [[nodiscard]] int overhead() const
        {
            auto const count = static_cast<int>(_table->columns.size());
            switch (_config->style)
            {
                case TableStyle::Bordered: return (count + 1) + (2 * count); // borders + padding
                case TableStyle::Compact: return 1 + (2 * (count - 1));      // leading space + gaps
                case TableStyle::Plain: break;
            }
            return 2 * (count - 1); // gaps only
        }

        /// Terminal-width-aware shrinking
        void shrinkToTerminal()
        {
            auto const total = std::accumulate(_widths.begin(), _widths.end(), 0);
            if (_config->terminalWidth <= 0 || total <= 0 || total + overhead() <= _config->terminalWidth)
                return;
            auto const available =
                std::max(static_cast<int>(_widths.size()) * 4, _config->terminalWidth - overhead());
            for (auto& width: _widths)
                width = std::max(4, static_cast<int>(static_cast<int64_t>(width) * available / total));
        }

        /// After terminal-width shrinking, truncate auto-grow column cells to fit the final width
        void fitAutoGrowColumn()
        {
            if (_config->autoGrowColumn < 0
                || std::cmp_greater_equal(_config->autoGrowColumn, _widths.size()))
                return;
            auto const column = static_cast<size_t>(_config->autoGrowColumn);
            for (auto& cells: _cells)
                cells[column] = truncate(cells[column], _widths[column] - iconWidth(column));
        }

        [[nodiscard]] std::string header(size_t column) const
        {
            return padCell(_names[column], _widths[column], _table->columns[column].kind);
        }

        /// Renders a data cell, applying file decoration (icon prefix, SGR color, OSC 8 hyperlink) for the
        /// name column. Escapes are emitted only here, wrapping content that is padded by its plain text, so
        /// none of the width arithmetic above can be inflated by them. The icon (when shown) is visible
        /// content and counts toward the padding.
        void renderDataCell(std::string& out, size_t rowIndex, size_t column) const
        {
            auto const& text = _cells[rowIndex][column];
            auto const kind = _table->columns[column].kind;
            auto const& file = _table->rows[rowIndex].file;
            if ((_decoratesFiles || _linksFiles) && column == 0 && file)
            {
                renderFileName(out, _table->rows[rowIndex].cells[column], text, *file);
            }
            else if (_config->useColor && kind == ColumnKind::Mode)
            {
                // Padding must use the plain-text length, not the SGR-inflated length.
                out += colorizePermissions(text);
                appendRepeated(out, " ", _widths[column] - displayWidth(text));
            }
            else
            {
                out += padCell(text, _widths[column], kind);
            }
        }

        /// @param name The name alone.
        /// @param text What the cell shows, which can be longer or shorter than the name.
        void renderFileName(std::string& out,
                            std::string_view name,
                            std::string const& text,
                            TableFile const& file) const
        {
            auto const decoration = _decoratesFiles
                                        ? getFileDecoration(name, file.isDirectory, file.mode, file.isSymlink)
                                        : FileDecoration {};
            auto const sgr = _decoratesFiles ? sgrSequence(decoration.style) : std::string {};
            // Not from the text: a truncated name stays clickable to the right file precisely because the URI
            // never comes from the cell text.
            auto const uri = _linksFiles && !file.path.empty()
                                 ? core::platform::fileUri(file.path, _config->uriHost)
                                 : std::string {};

            if (!uri.empty())
                core::tui::protocols::appendHyperlinkOpen(out, uri);
            out += sgr;
            if (_showsIcons)
            {
                out += decoration.icon;
                out += ' ';
            }
            out += text;
            if (!sgr.empty())
                out += "\033[m";
            if (!uri.empty())
                out += core::tui::protocols::HyperlinkClose;
            // Padding sits outside both the link and the SGR span, so clicking the blank filler does nothing
            // and the highlight stops at the name. Always trailing, since a name is never right-aligned.
            appendRepeated(out, " ", _widths[0] - (displayWidth(text) + iconWidth(0)));
        }

        [[nodiscard]] std::string horizontalRule(core::tui::BorderChars const& border,
                                                 std::string_view left,
                                                 std::string_view mid,
                                                 std::string_view right) const
        {
            auto line = std::string { _emphasis.dim };
            line += left;
            for (auto const column: columns())
            {
                if (column > 0)
                    line += mid;
                appendRepeated(line, border.horizontal, _widths[column] + 2); // +2 for padding
            }
            line += right;
            line += _emphasis.reset;
            line += '\n';
            return line;
        }

        [[nodiscard]] std::string renderBordered() const
        {
            auto const border = core::tui::BorderChars::fromStyle(core::tui::BorderStyle::Rounded);
            auto result = horizontalRule(border, border.topLeft, border.topT, border.topRight);
            auto const appendVertical = [&] {
                result += _emphasis.dim;
                result += border.vertical;
                result += _emphasis.reset;
            };

            appendVertical();
            for (auto const column: columns())
            {
                result += ' ';
                result += _emphasis.bold;
                result += header(column);
                result += _emphasis.reset;
                result += ' ';
                appendVertical();
            }
            result += '\n';
            result += horizontalRule(border, border.leftT, border.cross, border.rightT);

            for (auto const rowIndex: std::views::iota(size_t { 0 }, _cells.size()))
            {
                appendVertical();
                for (auto const column: columns())
                {
                    result += ' ';
                    renderDataCell(result, rowIndex, column);
                    result += ' ';
                    appendVertical();
                }
                result += '\n';
            }
            result += horizontalRule(border, border.bottomLeft, border.bottomT, border.bottomRight);
            return result;
        }

        [[nodiscard]] std::string renderCompact() const
        {
            auto result = std::string {};
            auto const appendLine = [&](auto const& appendCell) {
                result += ' ';
                for (auto const column: columns())
                {
                    if (column > 0)
                        result += "  "; // 2-space gap
                    appendCell(column);
                }
                result += '\n';
            };

            appendLine([&](size_t column) {
                result += _emphasis.bold;
                result += header(column);
                result += _emphasis.reset;
            });
            appendLine([&](size_t column) { appendRepeated(result, "\u2500", _widths[column]); }); // ─
            for (auto const rowIndex: std::views::iota(size_t { 0 }, _cells.size()))
                appendLine([&](size_t column) { renderDataCell(result, rowIndex, column); });
            return result;
        }

        /// No icons, colors or links.
        [[nodiscard]] std::string renderPlain() const
        {
            auto result = std::string {};
            auto const appendLine = [&](auto const& textOf) {
                for (auto const column: columns())
                {
                    if (column > 0)
                        result += "  ";
                    result += textOf(column);
                }
                result += '\n';
            };

            appendLine([&](size_t column) { return header(column); });
            for (auto const& cells: _cells)
                appendLine([&](size_t column) {
                    return padCell(cells[column], _widths[column], _table->columns[column].kind);
                });
            return result;
        }

        Table const* _table;
        TableConfig const* _config;
        bool _decoratesFiles;
        bool _showsIcons;
        bool _linksFiles;
        Emphasis _emphasis;
        std::vector<std::string> _names;              ///< The names of the columns, as they are shown.
        std::vector<std::vector<std::string>> _cells; ///< What is shown, by rows and columns.
        std::vector<int> _widths;                     ///< By columns, with the icon.
    };
} // namespace

std::string formatTable(Table const& table, TableConfig const& config)
{
    if (table.rows.empty() || table.columns.empty())
        return "[]\n";
    return TableRenderer { table, config }.render();
}

} // namespace endo
