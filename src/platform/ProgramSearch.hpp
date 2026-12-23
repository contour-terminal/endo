// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Environment.hpp>
#include <core/platform/FileSystem.hpp>

#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace endo::platform
{

/// Whether an Endo script has to be a program for the system.
enum class ScriptRule : std::uint8_t
{
    Program,   ///< It has to be executable like any other file.
    RunByEndo, ///< It only has to exist, since endo runs it.
};

/// Programs by their names.
using ProgramTable = std::map<std::string, std::filesystem::path, std::less<>>;

/// How a system recognizes programs. The default is a POSIX system.
struct ProgramRules
{
    std::string_view separators = "/"; ///< What separates the parts of a path.
    char listSeparator = ':';          ///< What separates the directories in PATH.

    /// The endings of programs if PATHEXT names none. Empty if programs need no ending.
    std::span<std::string_view const> endings;

    ScriptRule scripts = ScriptRule::Program; ///< What holds for files that end with `.endo`.

    /// If set, the only programs that a search by name finds, whatever is in PATH. For tests. Must outlive
    /// the rules.
    ProgramTable const* known = nullptr;
};

/// The rules of Windows.
/// @return They are the same on every system, so that tests can use them.
[[nodiscard]] ProgramRules windowsProgramRules() noexcept;

/// @return The rules of the system this runs on.
[[nodiscard]] ProgramRules nativeProgramRules() noexcept;

/// @param name What stands for a program.
/// @param rules How the system recognizes programs.
/// @return Whether it is taken as a path, because it has a separator in it, and not searched for.
[[nodiscard]] bool isProgramPath(std::string_view name, ProgramRules const& rules) noexcept;

/// @param file The path or name of a file.
/// @return Whether endo has to run it: its name ends with `.endo`.
[[nodiscard]] bool isEndoScript(std::string_view file) noexcept;

/// How many programs to look for.
enum class SearchExtent : std::uint8_t
{
    First, ///< Only the one that would run.
    All,   ///< One in every directory that has one.
};

/// Finds programs: files that may be executed, in the directories of PATH, or at a path if @p name is one.
///
/// On Windows, a name with one of the endings in PATHEXT, or that of an Endo script, is used as it is. To
/// others each ending is added in turn, so that an extensionless `docker` shim does not shadow the real
/// `docker.exe`.
/// A name that has another ending, such as `python3.11`, is used as it is if there is such a file anywhere,
/// and tried with the endings only if not.
/// A path without an ending, such as `./tool`, is tried with the endings first, and then as it is.
/// @param name The name or path of the program, in UTF-8.
/// @param environment Has PATH and, for programs with endings, PATHEXT.
/// @param files Where to look.
/// @param rules How the system recognizes programs.
/// @param extent Whether to stop at the first one.
/// @return Their paths, in the order of PATH. They need not be UTF-8.
[[nodiscard]] std::vector<std::filesystem::path> locatePrograms(std::string_view name,
                                                                core::Environment const& environment,
                                                                core::platform::FileSystem const& files,
                                                                ProgramRules const& rules,
                                                                SearchExtent extent);

/// @brief Splits $PATH into its directory entries, dropping empty ones.
/// @param env Environment provider, used to read PATH.
/// @return The $PATH directories in order; empty when PATH is unset.
[[nodiscard]] std::vector<std::filesystem::path> pathDirectories(core::Environment const& env);

/// @brief Returns the endings of files that can be run.
/// @param env Environment provider, used to read PATHEXT.
/// @return On Windows the entries of PATHEXT in lower case, or a default list; elsewhere none.
[[nodiscard]] std::vector<std::string> executableExtensions(core::Environment const& env);

/// @brief Searches $PATH for executables.
///
/// As locatePrograms(), with the rules of this system.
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
