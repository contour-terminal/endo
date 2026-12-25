// SPDX-License-Identifier: Apache-2.0
#include "SystemSolver.hpp"

#include <verifier/DirectSolver.hpp>
#include <verifier/InstalledSolver.hpp>
#include <verifier/Z3Library.hpp>

namespace endo::check
{

namespace
{
    using Opened = std::expected<std::unique_ptr<verifier::Solver>, verifier::SolverError>;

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
          .open = verifier::openInstalledSolver },
        { .name = "z3-direct", .help = "Z3 in the same process", .open = openDirect },
    };
}

} // namespace endo::check
