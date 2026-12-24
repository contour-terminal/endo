// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file SourceEnvironment.hpp
/// @brief `source-env`: runs a script of another shell and takes over what it does to the environment.

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <commands/CommandWord.hpp>
#include <commands/Pipeline.hpp>

namespace endo::commands
{

/// A variable that a script has changed.
struct VariableChange
{
    std::string name;                 ///< Its name.
    std::optional<std::string> value; ///< What it is now; nothing if it was removed.
    bool operator==(VariableChange const&) const = default;
};

/// What a script has done, as its wrapper tells.
struct ScriptReport
{
    std::string output;                  ///< What the script itself wrote.
    int exitCode = 0;                    ///< How it ended.
    std::vector<VariableChange> changes; ///< In the order of the names.
    bool operator==(ScriptReport const&) const = default;
};

/// How a wrapper divides the variables.
enum class VariableEnd : std::uint8_t
{
    Nul,      ///< Each ends with a NUL, so a value can have several lines.
    LineFeed, ///< Each ends with its line. A line without `=` belongs to the value before it.
};

/// What stands on a line of its own in front of and behind each list of the variables.
inline constexpr auto VariablesMark = std::string_view { "--- endo: variables 2f1c7e0a ---" };

/// Reads what a wrapper has written: the variables before the script, the output of the script, and its exit
/// code with the variables after it.
/// @param text What it has written.
/// @param end How it divides the variables.
/// @return What the script has done; nothing if the end is missing, as when the script calls `exit`.
[[nodiscard]] std::optional<ScriptReport> readScriptReport(std::string text, VariableEnd end);

/// Runs a script with the shell it is for, and sets, changes and removes the variables that it has set,
/// changed and removed. The working directory stays, and so do the variables that only describe a shell.
/// @param arguments The script, `.sh`, `.ps1` and on Windows `.bat` or `.cmd`, and its arguments; at least
///                  one.
/// @param services What it needs.
/// @return What the script wrote, or how it ended. If it fails, its variables count all the same, unless it
///         calls `exit`.
[[nodiscard]] PipelineResult takeEnvironmentOf(std::span<CommandWord const> arguments, Services& services);

} // namespace endo::commands
