// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <optional>
#include <span>
#include <string_view>

#include <verifier/ScriptRunner.hpp>

/// @file SolverWorker.hpp
/// The other side of SolverProcess: `endo --solver-worker`, a process that does nothing but ask Z3. If Z3
/// crashes, or does not come to an end, only this process is lost.
namespace endo::verifier
{

/// The only argument of endo for this.
inline constexpr auto SolverOption = std::string_view { "--solver-worker" };

/// Answers scripts from the standard input until it ends. The first message that it writes is the identity of
/// the solver, which is empty if there is none.
/// @param load Loads the solver.
/// @return The exit code.
[[nodiscard]] int serveSolver(LoadSolver load);

/// Does that with Z3 if the arguments of endo ask for it. To be called at the start of `main`.
/// @param arguments The arguments, without the name of the program.
/// @return The exit code for `main`, or nothing if the arguments mean something else.
[[nodiscard]] std::optional<int> runSolverWorker(std::span<char const* const> arguments);

} // namespace endo::verifier
