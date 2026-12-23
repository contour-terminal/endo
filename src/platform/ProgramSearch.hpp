// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Environment.hpp>
#include <core/platform/FileSystem.hpp>

#include <cstdint>
#include <expected>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace endo::platform
{

/// @brief Splits $PATH into its directory entries, dropping empty ones.
/// @param env Environment provider, used to read PATH.
/// @return The $PATH directories in order; empty when PATH is unset.
[[nodiscard]] std::vector<std::filesystem::path> pathDirectories(core::Environment const& env);

/// @brief Returns the endings of files that can be run.
/// @param env Environment provider, used to read PATHEXT.
/// @return On Windows the entries of PATHEXT in lower case, or a default list; elsewhere none.
[[nodiscard]] std::vector<std::string> executableExtensions(core::Environment const& env);

/// How many programs to look for.
enum class SearchExtent : std::uint8_t
{
    First, ///< Only the one that would run.
    All,   ///< One in every directory that has one.
};

/// @brief Searches $PATH for executables.
///
/// On Windows a name with an ending is used as it is. One without is tried only with the entries of PATHEXT,
/// as cmd.exe and PowerShell do, so that an extensionless `docker` shim does not shadow the real
/// `docker.exe`.
/// @param env Environment provider, used to read PATH and PATHEXT.
/// @param files Where to look.
/// @param name Bare name of a program (no path separators).
/// @param extent Whether to stop at the first one.
/// @return Their paths, in the order of $PATH.
[[nodiscard]] std::vector<std::string> searchPath(core::Environment const& env,
                                                  core::platform::FileSystem const& files,
                                                  std::string_view name,
                                                  SearchExtent extent);

/// Why there is no program to run.
enum class ProgramSearchError : std::uint8_t
{
    NotFound, ///< There is none of that name.
    NoPath,   ///< It has to be searched, but there is no PATH.
};

/// @brief Finds what a command line runs.
/// @param env Environment provider, used to read PATH and PATHEXT.
/// @param files Where to look.
/// @param name The program as the user wrote it: a path if it has a separator, otherwise a name to search.
/// @return Its path. That may also be an `.endo` file, which need not be executable.
[[nodiscard]] std::expected<std::filesystem::path, ProgramSearchError> findProgram(
    core::Environment const& env, core::platform::FileSystem const& files, std::string const& name);

} // namespace endo::platform
