// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file BuiltinProcess.hpp
/// @brief Built-in commands in processes of their own: `endo --builtin NAME ARGS`.
///
/// Jobs need that: only a process can be stopped and continued.

#include <optional>
#include <span>
#include <string>
#include <string_view>

#include <commands/CommandWord.hpp>

namespace endo::commands
{

/// The first argument of endo for this.
inline constexpr auto BuiltinOption = std::string_view { "--builtin" };

/// @param arguments The arguments for the command, without its name.
/// @return The first argument of endo: `--builtin`, followed by where the data words are, if there are any:
///         `--builtin=1,3s` for the first argument and for the third, which is one of WordOrigin::Split.
[[nodiscard]] std::string builtinOption(std::span<CommandWord const> arguments);

/// Runs a built-in command if the arguments of endo ask for one. To be called at the start of `main`.
///
/// The command uses the standard streams of the process. Its arguments are written words, except those that
/// the option names, see builtinOption(). Commands that change the process they run in, such as `cd`, are
/// refused.
/// @param arguments The arguments of endo, without its own name.
/// @return The exit code for `main`, or nothing if the arguments mean something else.
[[nodiscard]] std::optional<int> runBuiltinProcess(std::span<char const* const> arguments);

} // namespace endo::commands
