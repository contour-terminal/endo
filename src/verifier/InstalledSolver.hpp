// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/platform/FileSystem.hpp>

#include <expected>
#include <filesystem>
#include <memory>

#include <verifier/Solver.hpp>

/// @file InstalledSolver.hpp
/// The solver that comes with endo.
namespace endo::verifier
{

/// @return Z3 in another process of this program, which has to call runSolverWorker(); or why it cannot be
/// asked.
[[nodiscard]] std::expected<std::unique_ptr<Solver>, SolverError> openInstalledSolver();

/// The same solver, which is only started for what it has not shown before about the same program.
/// @param files The file system; must outlive the solver.
/// @param folder Where proofs are kept, see KeptProofs.
/// @param program The path of the program.
/// @return It. If its library is not known, nothing is kept.
[[nodiscard]] std::expected<std::unique_ptr<Solver>, SolverError> openKeepingSolver(
    core::platform::FileSystem const& files,
    std::filesystem::path const& folder,
    std::filesystem::path const& program);

} // namespace endo::verifier
