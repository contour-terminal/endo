// SPDX-License-Identifier: Apache-2.0
#include <format>
#include <utility>

#include <verifier/DirectSolver.hpp>
#include <verifier/SmtLib.hpp>

namespace endo::verifier
{

DirectSolver::DirectSolver(std::unique_ptr<ScriptRunner> runner, SolverLimits limits):
    _runner { std::move(runner) }, _limits { limits }
{
}

std::expected<Verdict, SolverError> DirectSolver::decide(Terms const& terms, Question const& question)
{
    // Nobody else ends it if it takes too long.
    auto const timeLimit =
        std::format("(set-option :timeout {})\n", std::uint64_t { _limits.seconds } * 1000);
    return readAnswer(terms, question, _runner->run(timeLimit + toSmtLib(terms, question, _limits)));
}

} // namespace endo::verifier
