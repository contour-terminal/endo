// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <expected>
#include <functional>
#include <memory>
#include <string>

#include <verifier/Solver.hpp>
#include <verifier/SolverProcess.hpp>

namespace endo::verifier
{

/// Starts a process with a solver, or gives null.
using StartSolver = std::function<std::unique_ptr<SolverProcess>()>;

/// Asks a solver that runs in a process of its own. If that ends or takes too long, the question is open, and
/// the next one gets a new process.
class WorkerSolver final: public Solver
{
  public:
    /// @param start Starts the process.
    /// @param limits For each question.
    /// @return The solver, or NotFound if the process has none, or NotRun if there is no such process.
    [[nodiscard]] static std::expected<std::unique_ptr<WorkerSolver>, SolverError> open(
        StartSolver start, SolverLimits limits = {});

    [[nodiscard]] std::string identity() const override { return _identity; }

    [[nodiscard]] std::expected<Verdict, SolverError> decide(Terms const& terms,
                                                             Question const& question) override;

  private:
    /// @param start Starts the process.
    /// @param process The first one.
    /// @param identity What it said.
    /// @param limits For each question.
    WorkerSolver(StartSolver start,
                 std::unique_ptr<SolverProcess> process,
                 std::string identity,
                 SolverLimits limits);

    StartSolver _start;
    std::unique_ptr<SolverProcess> _process; ///< Null after one that did not answer.
    std::string _identity;
    SolverLimits _limits;
};

} // namespace endo::verifier
