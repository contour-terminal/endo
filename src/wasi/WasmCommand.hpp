// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file WasmCommand.hpp
/// `endo wasm run`: runs a WebAssembly file in this process. The shell starts such a process for a command
/// that is a WebAssembly file, see platform/WasmProgram.hpp, so that it is a program like every other: the
/// system connects its streams, and Ctrl-C, Ctrl-Z and signals do to it what they do to the process.

#include <core/Environment.hpp>
#include <core/platform/FileSystem.hpp>

#include <iosfwd>
#include <span>

namespace endo::wasi
{

/// What the command works with. All of it must outlive the call.
struct Surroundings
{
    core::Environment const& environment;    ///< The variables, of which the program sees those granted.
    core::platform::FileSystem const& files; ///< Where the program is.
    std::ostream& output;                    ///< For the help. The program writes to that of the process.
    std::ostream& errors;                    ///< For messages. The same holds.
};

/// Does what `endo wasm` was asked to.
/// @param words What stands behind `endo wasm`.
/// @param surroundings What it works with.
/// @return The exit code: that of the program, if it ran to its end. Otherwise 134 if it ran into a trap, 127
/// if
///         there is no such file, 126 if it cannot be run, and 125 for everything else.
[[nodiscard]] int runWasmCommand(std::span<char const* const> words, Surroundings const& surroundings);

} // namespace endo::wasi
