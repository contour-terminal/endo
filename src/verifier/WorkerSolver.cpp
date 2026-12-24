// SPDX-License-Identifier: Apache-2.0
#include <chrono>
#include <utility>

#include <verifier/SmtLib.hpp>
#include <verifier/WorkerSolver.hpp>

namespace endo::verifier
{

namespace
{
    /// A process that has just started, and what it said about itself.
    struct Started
    {
        std::unique_ptr<SolverProcess> process;
        std::string identity;
    };

    [[nodiscard]] std::expected<Started, SolverError> startWith(StartSolver const& start)
    {
        // Loading takes a few milliseconds, but a busy computer can take much longer.
        constexpr auto StartLimit = std::chrono::seconds { 60 };
        auto process = start();
        if (!process)
            return std::unexpected(SolverError::NotRun);
        auto identity = process->receive(StartLimit);
        if (!identity)
            return std::unexpected(SolverError::NotRun);
        if (identity->empty())
            return std::unexpected(SolverError::NotFound);
        return Started { .process = std::move(process), .identity = *std::move(identity) };
    }
} // namespace

WorkerSolver::WorkerSolver(StartSolver start,
                           std::unique_ptr<SolverProcess> process,
                           std::string identity,
                           SolverLimits limits):
    _start { std::move(start) },
    _process { std::move(process) },
    _identity { std::move(identity) },
    _limits { limits }
{
}

std::expected<std::unique_ptr<WorkerSolver>, SolverError> WorkerSolver::open(StartSolver start,
                                                                             SolverLimits limits)
{
    auto started = startWith(start);
    if (!started)
        return std::unexpected(started.error());
    return std::unique_ptr<WorkerSolver> { new WorkerSolver {
        std::move(start), std::move(started->process), std::move(started->identity), limits } };
}

std::expected<Verdict, SolverError> WorkerSolver::decide(Terms const& terms, Question const& question)
{
    if (!_process)
    {
        auto started = startWith(_start);
        if (!started)
            return std::unexpected(started.error());
        _process = std::move(started->process);
    }
    // The limit of steps alone does not end every question.
    auto const output = _process->send(toSmtLib(terms, question, _limits)).and_then([&] {
        return _process->receive(std::chrono::seconds { _limits.seconds });
    });
    if (output)
        return readAnswer(terms, question, *output);
    _process.reset();
    return Verdict { .answer = Answer::Unknown,
                     .example = {},
                     .reason = output.error() == Silence::TooLate ? "it took too long"
                                                                  : "the solver ended by itself" };
}

} // namespace endo::verifier
