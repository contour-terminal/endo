// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <shell/TTY.hpp>

#include <core/Environment.hpp>
#include <core/platform/ProcessEnvironment.hpp>

#include <cstdint>
#include <filesystem>

/// @file ShellVariables.hpp
/// The environment variables that every shell sets, also for scripts and `endo -c`.

namespace endo::interactive
{

/// Where a system says which directory is the user's.
enum class SystemHome : uint8_t
{
    InHome,        ///< In `HOME`, which is left as it is.
    InUserProfile, ///< Windows: in `USERPROFILE`. `HOME` need not be there, and `$HOME` is written
                   ///< everywhere.
};

/// What holds for the system this runs on.
inline constexpr auto NativeSystemHome =
    std::filesystem::path::preferred_separator == '/' ? SystemHome::InHome : SystemHome::InUserProfile;

/// Sets `SHELL` to the path of endo, `PWD`, and `ENDO_SHLVL` to one more than it was. With
/// SystemHome::InUserProfile, `HOME` is exported with the value of `USERPROFILE` if it is not set or empty.
/// @param variables Where to set them.
/// @param directory The working directory.
/// @param home Where the system says which directory is the user's.
void setShellVariables(core::platform::ProcessEnvironment& variables,
                       std::filesystem::path const& directory,
                       SystemHome home = NativeSystemHome);

/// Sets `LINES` and `COLUMNS`. Programs do not inherit them, since they would not learn of a new size.
/// @param variables Where to set them.
/// @param size The size of the terminal.
void setTerminalSize(core::platform::ProcessEnvironment& variables, TerminalSize const& size);

/// @param variables The environment, after setShellVariables().
/// @return How many shells this one runs in; 0 for the outermost.
[[nodiscard]] int shellLevelOf(core::Environment const& variables);

} // namespace endo::interactive
