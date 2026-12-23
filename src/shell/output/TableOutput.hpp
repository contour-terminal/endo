// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file TableOutput.hpp
/// @brief Writes a table as the shell shows a value: with all that a terminal can do, or plain for a pipe or
/// file.

#include <shell/TTY.hpp>
#include <shell/output/TableFormatter.hpp>

#include <core/platform/Types.hpp>

#include <platform/Streams.hpp>

namespace endo
{

/// What the user can choose about listings of files.
struct ListingSettings
{
    bool icons = true;          ///< Whether each file has an icon.
    bool directorySlash = true; ///< Whether the name of a directory ends with a slash.
    bool hyperlinks = true;     ///< Whether names are links.
};

/// @param output Where a table goes.
/// @param settings What the user has chosen.
/// @return Whether writeTable() makes links there. Only then does it need TableFile::path.
[[nodiscard]] bool linksFiles(core::platform::NativeHandle output, ListingSettings const& settings);

/// Writes a table.
/// @param tty Tells how wide the terminal is.
/// @param output Where to write to. Only a terminal gets borders, colors, icons and links.
/// @param table The table.
/// @param settings What the user has chosen.
/// @return What writing ended with.
platform::WriteResult writeTable(TTY const& tty,
                                 core::platform::NativeHandle output,
                                 Table const& table,
                                 ListingSettings const& settings);

} // namespace endo
