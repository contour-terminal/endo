// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file WasmProgram.hpp
/// WebAssembly files as programs. The system cannot start them, so endo starts itself to run them:
/// `endo wasm run -- FILE ARGS`.

#include <core/platform/FileSystem.hpp>

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include <platform/Process.hpp>

namespace endo::platform
{

/// The first argument of endo for everything about WebAssembly files.
inline constexpr auto WasmSubcommand = std::string_view { "wasm" };

/// The second one to run such a file.
inline constexpr auto WasmRunVerb = std::string_view { "run" };

/// The option of that which lets the program see an environment variable: `--env NAME`.
inline constexpr auto WasmEnvironmentOption = std::string_view { "--env" };

/// Ends these options. The file stands behind it, and then the arguments of the program.
inline constexpr auto EndOfWasmOptions = std::string_view { "--" };

/// Tells whether a file is WebAssembly: whether it begins with `\0asm`, whatever its name is.
/// @param files Where the file is.
/// @param file Its path.
/// @return False also if it cannot be read.
[[nodiscard]] bool isWebAssembly(core::platform::FileSystem const& files, std::filesystem::path const& file);

/// What endo has to be started with to run a WebAssembly file, in front of the arguments of the program.
/// @param program The file.
/// @param variables The variables that are set for the program. It gets to see these, since they were written
///                  for it, but no others of the environment.
/// @return The arguments. They name the variables without their values, which others could read in the list
/// of
///         processes: endo has to inherit them.
[[nodiscard]] std::vector<std::string> wasmRunnerArguments(std::filesystem::path const& program,
                                                           EnvironmentOverlay const& variables);

/// Has endo run the program of @p config if it is a WebAssembly file; leaves every other one as it is.
/// @param config What is about to be started, with its program, arguments and variables.
/// @param files Where the program is.
/// @param endoProgram The program endo.
/// @return The same, or what starts endo.
[[nodiscard]] SpawnConfig withWasmRunner(SpawnConfig config,
                                         core::platform::FileSystem const& files,
                                         std::filesystem::path const& endoProgram);

} // namespace endo::platform
