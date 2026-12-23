// SPDX-License-Identifier: Apache-2.0
#include "TableOutput.hpp"

#include <core/platform/SystemInfo.hpp>

namespace endo
{

bool linksFiles(core::platform::NativeHandle output, ListingSettings const& settings)
{
    // Gated on terminal-ness alone, not on color: escapes must not reach a pipe or a
    // redirect, but disabling colors or icons must not cost the user clickable names.
    return settings.hyperlinks && core::platform::isTerminal(output);
}

platform::WriteResult writeTable(TTY const& tty,
                                 core::platform::NativeHandle output,
                                 Table const& table,
                                 ListingSettings const& settings)
{
    auto const isTerminal = core::platform::isTerminal(output);
    auto config = TableConfig {};
    config.style = isTerminal ? TableStyle::Bordered : TableStyle::Plain;
    config.useColor = isTerminal;
    config.controls = isTerminal ? ControlCharacters::Replace : ControlCharacters::Keep;
    config.showIcons = settings.icons;
    config.showDirectorySlash = settings.directorySlash;
    config.useHyperlinks = linksFiles(output, settings);
    config.uriHost = core::platform::cachedHostName();
    // Let the name column auto-grow for files (ls output)
    if (hasFiles(table))
        config.autoGrowColumn = 0;
    if (isTerminal)
        if (auto const size = tty.getSize())
            config.terminalWidth = size->cols;
    return platform::writeAll(output, formatTable(table, config));
}

} // namespace endo
