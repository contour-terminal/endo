// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file NativeTerminal.hpp
/// @brief The terminal of the system. The implementations are in posix/ and windows/.

#include <core/platform/Types.hpp>

#include <memory>

#include <commands/Context.hpp>
#include <commands/Jobs.hpp>

namespace endo::commands
{

/// Makes the terminal that jobs take turns with.
///
/// The process ignores `SIGTTOU` from then on, since it could not take the terminal back otherwise. It has to
/// handle or ignore `SIGTSTP` itself: Ctrl-Z reaches it while no job owns the terminal.
/// @param terminal The standard input of the shell; has to stay open as long as the result lives.
/// @return The terminal, or null if this is none, or if the system has no process groups, as Windows.
[[nodiscard]] std::unique_ptr<JobTerminal> nativeJobTerminal(core::platform::NativeHandle terminal);

/// @param input The standard input of a command.
/// @param output The standard output of a command.
/// @return What the system tells about the terminal of a command. The rest stays unknown.
[[nodiscard]] TerminalProperties nativeTerminalProperties(core::platform::NativeHandle input,
                                                          core::platform::NativeHandle output);

} // namespace endo::commands
