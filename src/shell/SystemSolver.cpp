// SPDX-License-Identifier: Apache-2.0
#include "SystemSolver.hpp"

#include <string>

#include <platform/InstallPaths.hpp>
#include <verifier/DirectSolver.hpp>
#include <verifier/SolverProcess.hpp>
#include <verifier/SolverWorker.hpp>
#include <verifier/WorkerSolver.hpp>
#include <verifier/Z3Library.hpp>

namespace endo::check
{

namespace
{
    using Opened = std::expected<std::unique_ptr<verifier::Solver>, verifier::SolverError>;

    [[nodiscard]] Opened openWorker()
    {
        auto const program = platform::executablePath();
        if (!program)
            return std::unexpected(verifier::SolverError::NotRun);
        return verifier::WorkerSolver::open([path = *program] {
            return verifier::startSolverProcess(path, { std::string { verifier::SolverOption } });
        });
    }

    [[nodiscard]] Opened openDirect()
    {
        auto z3 = verifier::loadZ3();
        if (!z3)
            return std::unexpected(verifier::SolverError::NotFound);
        return std::make_unique<verifier::DirectSolver>(std::move(z3));
    }
} // namespace

std::vector<SolverChoice> systemSolvers()
{
    return {
        { .name = "z3",
          .help = "Z3 in another process of endo, so that a crash of it costs only one proof",
          .open = openWorker },
        { .name = "z3-direct", .help = "Z3 in the same process", .open = openDirect },
    };
}

} // namespace endo::check
