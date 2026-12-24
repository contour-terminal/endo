// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <expected>
#include <memory>

#include <verifier/Solver.hpp>

/// @file SystemSolver.hpp
/// The solver of the computer, for `endo check --prove`.
namespace endo::check
{

/// @return Z3, from the path in `ENDO_Z3` or, without that variable, from `PATH`; or why there is none.
[[nodiscard]] std::expected<std::unique_ptr<verifier::Solver>, verifier::SolverError> openSystemSolver();

} // namespace endo::check
