// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <vector>

#include "CheckCommand.hpp"

/// @file SystemSolver.hpp
/// The solvers that come with endo, for `endo check --prove`.
namespace endo::check
{

/// @return What `--solver` can name. The first one is asked without that option.
[[nodiscard]] std::vector<SolverChoice> systemSolvers();

} // namespace endo::check
