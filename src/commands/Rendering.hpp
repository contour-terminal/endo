// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <filesystem>
#include <string_view>

#include <commands/Context.hpp>

namespace endo::commands
{

/// Outputs the help text of a command: rendered on a terminal, otherwise as it is.
/// @param context The command's context.
/// @param markdown The text.
/// @return The exit code, always 0.
int renderHelp(Context& context, std::string_view markdown);

/// Renders a markdown document for a terminal, with large titles and Sixel pictures.
/// @param context The command's context. Its output has to be a terminal.
/// @param markdown The text.
/// @param baseDirectory Where relative paths of pictures start.
/// @param indent The left margin of every line, in columns.
void renderDocument(Context& context,
                    std::string_view markdown,
                    std::filesystem::path const& baseDirectory,
                    int indent);

} // namespace endo::commands
