// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <expected>
#include <memory>

#include <verifier/Solver.hpp>

/// @file InstalledSolver.hpp
/// The solver that comes with endo.
namespace endo::verifier
{

/// @return Z3 in another process of this program, which has to call runSolverWorker(); or why it cannot be
/// asked.
[[nodiscard]] std::expected<std::unique_ptr<Solver>, SolverError> openInstalledSolver();

} // namespace endo::verifier
