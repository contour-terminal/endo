// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Environment.hpp>
#include <core/platform/FileSystem.hpp>

#include <cstdint>
#include <filesystem>
#include <iosfwd>
#include <span>
#include <vector>

namespace endo::check
{

/// How errors are printed.
enum class ErrorStyle : uint8_t
{
    Plain,   ///< As text only.
    Colored, ///< With colors for a terminal.
};

/// Where the error stream goes.
enum class ErrorTarget : uint8_t
{
    Other,    ///< Into a file or another program.
    Terminal, ///< To a terminal.
};

/// What `endo check` takes from its surroundings.
struct CheckSettings
{
    /// Folders in which modules are looked for, behind those of `--module-path`. They need not exist.
    std::vector<std::filesystem::path> modulePaths;
    ErrorStyle errorStyle {}; ///< How errors are printed.
};

/// @param environment Read for the folder of the user's modules, see moduleFolders(), and for `NO_COLOR`.
/// @param target Where the error stream goes.
/// @return The settings for the command as the user runs it.
[[nodiscard]] CheckSettings checkSettingsFor(core::Environment const& environment, ErrorTarget target);

/// Runs the `endo check` subcommand: checks programs in the strict language. It reads files only, and never
/// runs a program.
///
/// The name hides a script `check` in the current folder; `endo ./check` runs that.
///
/// Errors go to `err` and a summary to `out`. With `--json` and `--tree`, `out` gets only what they ask for.
/// @param args The arguments behind `endo check`: files, folders and options.
/// @param fs The file system.
/// @param out The standard output.
/// @param err The standard error stream.
/// @param settings What the command takes from its surroundings.
/// @return 0 without errors; 1 with errors in a program, among them an imported module that cannot be read,
///         and if there is no tree for `--tree`; 2 for wrong usage, a file or folder among the arguments that
///         cannot be read, or output that cannot be written.
[[nodiscard]] int runCheckCommand(std::span<char const* const> args,
                                  core::platform::FileSystem const& fs,
                                  std::ostream& out,
                                  std::ostream& err,
                                  CheckSettings const& settings = {});

} // namespace endo::check
