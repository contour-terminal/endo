// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file CommandSafetyAnalyzer.hpp
/// @brief Static analysis of shell command strings for risk classification.

#include <span>
#include <string>
#include <string_view>

#include <agent/PermissionManager.hpp>
#include <agent/ProjectFolder.hpp>

namespace endo::agent
{

/// Result of analyzing a shell command for safety.
struct CommandAnalysis
{
    ToolRisk risk;      ///< The classified risk level.
    std::string reason; ///< Human-readable explanation of the classification.
    bool isInteractive; ///< Whether the command requires interactive terminal input.
};

/// Stateless analyzer for classifying shell command risk.
///
/// Examines a command string against known pattern lists to determine
/// whether it is read-only, mutating, unknown, destructive, or interactive (blocked).
/// For piped/chained commands, returns the highest risk segment.
///
/// A command is only read-only if everything in it is known to be: the command, its options, and that the
/// line consists of plain words. A name counts only while it means the usual command: a definition such as
/// `let ls = & rm x` makes `ls` unknown. The files that it names have to be in the project, and if the
/// command changes something, none of those that a program obeys by itself. Everything else is at least
/// ToolRisk::Unknown, so the user is asked.
class CommandSafetyAnalyzer
{
  public:
    /// @brief Classifies a shell command's risk level.
    /// @param command The shell command string to analyze.
    /// @param place Where the command would run.
    /// @param extraBlockedPatterns Additional patterns to treat as blocked.
    /// @return The analysis result with risk level and explanation.
    [[nodiscard]] static auto classify(std::string_view command,
                                       CommandPlace const& place,
                                       std::span<std::string const> extraBlockedPatterns = {})
        -> CommandAnalysis;

    /// @brief Checks if a command requires interactive terminal input.
    /// @param command The shell command string to check.
    /// @return True if the command is interactive (e.g. vim, top).
    [[nodiscard]] static auto isInteractive(std::string_view command) -> bool;
};

} // namespace endo::agent
