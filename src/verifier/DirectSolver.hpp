// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <memory>
#include <string>

#include <verifier/ScriptRunner.hpp>
#include <verifier/Solver.hpp>

namespace endo::verifier
{

/// Asks a solver in this process. That needs no other process, but if the solver crashes, this one is gone as
/// well, and only the solver itself keeps to the limits.
class DirectSolver final: public Solver
{
  public:
    /// @param runner The solver; not null.
    /// @param limits For each question.
    explicit DirectSolver(std::unique_ptr<ScriptRunner> runner, SolverLimits limits = {});

    [[nodiscard]] std::string identity() const override { return _runner->identity(); }

    [[nodiscard]] std::expected<Verdict, SolverError> decide(Terms const& terms,
                                                             Question const& question) override;

  private:
    std::unique_ptr<ScriptRunner> _runner;
    SolverLimits _limits;
};

} // namespace endo::verifier
