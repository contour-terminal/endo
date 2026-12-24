// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Environment.hpp>
#include <core/platform/FileSystem.hpp>

#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <iosfwd>
#include <memory>
#include <span>
#include <vector>

#include <frontend/check/EffectRules.hpp>
#include <verifier/Solver.hpp>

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

/// A solver that `--solver` can name.
struct SolverChoice
{
    std::string name; ///< Its name for the option.
    std::string help; ///< What it is, for the help.
    /// Gives the solver, or says why it cannot be asked.
    std::function<std::expected<std::unique_ptr<verifier::Solver>, verifier::SolverError>()> open;
};

/// What `endo check` takes from its surroundings.
struct CheckSettings
{
    /// Folders in which modules are looked for, behind those of `--module-path`. They need not exist.
    std::vector<std::filesystem::path> modulePaths;
    ErrorStyle errorStyle {}; ///< How errors are printed.
    /// Whether effects and endings are checked. With `--fix` and `--signatures` they always are.
    frontend::EffectChecks effects = frontend::DefaultEffectChecks;
    /// Tells how many names a file has (hard links), since `--fix` gives only one of them the new text.
    /// Empty: nobody knows.
    std::function<std::uintmax_t(std::filesystem::path const&)> namesOf;
    /// The solvers that `--prove` can ask. The first one is asked unless `--solver` names another.
    std::vector<SolverChoice> solvers;
};

/// @param environment Read for the folder of the user's modules, see moduleFolders(), and for `NO_COLOR`.
/// @param target Where the error stream goes.
/// @return The settings for the command as the user runs it.
[[nodiscard]] CheckSettings checkSettingsFor(core::Environment const& environment, ErrorTarget target);

/// Runs the `endo check` subcommand: checks programs in the strict language. It never runs a
/// program. With `--fix` it writes to the files that were asked for, and with `--signatures` to the
/// `.endoi` beside each module among them; otherwise it writes nothing.
///
/// The name hides a script `check` in the current folder; `endo ./check` runs that.
///
/// Errors go to `err` and a summary to `out`. With `--json` and `--tree`, `out` gets only what they ask for.
/// With `--fix`, the files are corrected first, and what is left in them is reported.
/// @param args The arguments behind `endo check`: files, folders and options.
/// @param fs The file system.
/// @param out The standard output.
/// @param err The standard error stream.
/// @param settings What the command takes from its surroundings.
/// @return 0 without errors; 1 with errors in a program, among them an imported module that cannot be read,
///         if there is no tree for `--tree`, and if `--fix` leaves a file as it is since its corrections
///         would not do; 2 for wrong usage, a file or folder among the arguments that cannot be read or, with
///         `--fix`, written, or output that cannot be written.
[[nodiscard]] int runCheckCommand(std::span<char const* const> args,
                                  core::platform::FileSystem const& fs,
                                  std::ostream& out,
                                  std::ostream& err,
                                  CheckSettings const& settings = {});

} // namespace endo::check
