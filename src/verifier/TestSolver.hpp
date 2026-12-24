// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <catch2/catch_test_macros.hpp>

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <platform/InstallPaths.hpp>
#include <verifier/SolverProcess.hpp>
#include <verifier/SolverWorker.hpp>
#include <verifier/WorkerSolver.hpp>

/// @file TestSolver.hpp
/// Test programs can be workers as endo can, see test_main.cpp.
namespace endo::verifier::testing
{

/// The argument for a worker that ends when it is asked.
inline constexpr auto EndingOption = std::string_view { "--solver-that-ends" };

/// The argument for a worker that never answers.
inline constexpr auto SilentOption = std::string_view { "--solver-that-is-silent" };

/// The argument for a worker without a solver.
inline constexpr auto MissingOption = std::string_view { "--solver-that-is-missing" };

/// @param option Which worker this program is to be.
/// @return It.
[[nodiscard]] inline std::unique_ptr<SolverProcess> startThisProgram(std::string_view option)
{
    return startSolverProcess(platform::executablePath().value(), std::vector { std::string { option } });
}

/// @return Z3, one for all tests of a program.
[[nodiscard]] inline Solver& theSolver()
{
    static auto const solver = WorkerSolver::open([] { return startThisProgram(SolverOption); });
    REQUIRE(solver.has_value());
    return **solver;
}

} // namespace endo::verifier::testing
