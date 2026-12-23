// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Environment.hpp>
#include <core/platform/FileSystem.hpp>

#include <filesystem>
#include <optional>
#include <span>
#include <string_view>

#include <commands/Patterns.hpp>

namespace endo::commands
{

/// How a system recognizes programs.
struct ProgramRules
{
    PathStyle pathStyle = NativePathStyle; ///< How paths, and lists of them, are written.

    /// The endings of programs if `PATHEXT` names none. Empty if programs need no ending.
    std::span<std::string_view const> endings;
};

/// @return The rules of the system this runs on.
[[nodiscard]] ProgramRules nativeProgramRules() noexcept;

/// @param name What stands for a program.
/// @param style How paths are written.
/// @return Whether it is taken as a path, because it has a separator in it, and not searched for.
[[nodiscard]] bool isProgramPath(std::string_view name, PathStyle style) noexcept;

/// @param file The path or name of a file.
/// @return Whether endo has to run it: its name ends with `.endo`.
[[nodiscard]] bool isEndoScript(std::string_view file) noexcept;

/// Finds a program: the first file with this name in the directories of `PATH` that may be executed.
/// @param name The name of the program, or a path if it has a separator in it.
/// @param environment Has `PATH` and, for programs with endings, `PATHEXT`.
/// @param files Where to look.
/// @param rules How the system recognizes programs.
/// @return The path of the program, which need not be UTF-8, or nothing.
[[nodiscard]] std::optional<std::filesystem::path> findProgram(std::string_view name,
                                                               core::Environment const& environment,
                                                               core::platform::FileSystem const& files,
                                                               ProgramRules const& rules);

} // namespace endo::commands
