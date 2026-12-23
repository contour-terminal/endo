// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file BuiltinProcess.hpp
/// @brief Built-in commands in processes of their own: `endo --builtin NAME ARGS`.
///
/// Jobs need that: only a process can be stopped and continued.

#include <optional>
#include <span>
#include <string_view>

namespace endo::commands
{

/// The first argument of endo for this.
inline constexpr auto BuiltinOption = std::string_view { "--builtin" };

/// Runs a built-in command if the arguments of endo ask for one. To be called at the start of `main`.
///
/// The command uses the standard streams of the process and reads its arguments as they are. Commands that
/// change the process they run in, such as `cd`, are refused.
/// @param arguments The arguments of endo, without its own name.
/// @return The exit code for `main`, or nothing if the arguments mean something else.
[[nodiscard]] std::optional<int> runBuiltinProcess(std::span<char const* const> arguments);

} // namespace endo::commands
