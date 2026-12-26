// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

/// @file InteractiveCommand.hpp
/// `endo` without a file, and with `-c`.

#include <codegen/Compiler.hpp>

namespace endo::interactive
{

/// Whether init.endo runs.
enum class Profile : uint8_t
{
    Used,
    LeftOut, ///< `--no-profile`.
};

/// What the user has chosen for a shell.
struct ShellOptions
{
    Profile profile = Profile::Used;
    std::vector<std::filesystem::path> moduleFolders; ///< For modules that every line can use.
    /// Where to note what the agent at the prompt does, if there is one: a file, or empty for one in the
    /// folder for that.
    std::optional<std::string> agentTrace = std::nullopt;
    codegen::ValueMemory memory = codegen::ValueMemory::Counted; ///< Where the lines keep their values.
};

/// Runs the interactive shell on Isoline on the terminal of this process.
/// @param options What the user has chosen.
/// @return The exit code of the shell; 1 if there is no terminal or if programs cannot be run here.
[[nodiscard]] int runInteractive(ShellOptions const& options);

/// Runs a text as if it was typed at the prompt: `endo -c`. Neither init.endo nor directory configs run.
/// @param text One or more lines. If they are incomplete, that is a mistake.
/// @param arguments What programs see as `args`.
/// @param options What the user has chosen.
/// @return The code that `exit` was called with, or else `$?` at the end.
[[nodiscard]] int runText(std::string const& text,
                          std::vector<std::string> const& arguments,
                          ShellOptions const& options);

} // namespace endo::interactive
