// SPDX-License-Identifier: Apache-2.0
#include <string>

#include <platform/InstallPaths.hpp>
#include <verifier/InstalledSolver.hpp>
#include <verifier/SolverProcess.hpp>
#include <verifier/SolverWorker.hpp>
#include <verifier/WorkerSolver.hpp>

namespace endo::verifier
{

std::expected<std::unique_ptr<Solver>, SolverError> openInstalledSolver()
{
    auto const program = platform::executablePath();
    if (!program)
        return std::unexpected(SolverError::NotRun);
    return WorkerSolver::open(
        [path = *program] { return startSolverProcess(path, { std::string { SolverOption } }); });
}

} // namespace endo::verifier
