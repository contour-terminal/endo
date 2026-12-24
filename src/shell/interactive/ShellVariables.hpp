// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <shell/TTY.hpp>

#include <core/Environment.hpp>
#include <core/platform/ProcessEnvironment.hpp>

#include <filesystem>

/// @file ShellVariables.hpp
/// The environment variables that every shell sets, also for scripts and `endo -c`.

namespace endo::interactive
{

/// Sets `SHELL` to the path of endo, `PWD`, and `ENDO_SHLVL` to one more than it was.
/// @param variables Where to set them.
/// @param directory The working directory.
void setShellVariables(core::platform::ProcessEnvironment& variables, std::filesystem::path const& directory);

/// Sets `LINES` and `COLUMNS`. Programs do not inherit them, since they would not learn of a new size.
/// @param variables Where to set them.
/// @param size The size of the terminal.
void setTerminalSize(core::platform::ProcessEnvironment& variables, TerminalSize const& size);

/// @param variables The environment, after setShellVariables().
/// @return How many shells this one runs in; 0 for the outermost.
[[nodiscard]] int shellLevelOf(core::Environment const& variables);

} // namespace endo::interactive
