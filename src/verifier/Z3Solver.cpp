// SPDX-License-Identifier: Apache-2.0
#include <array>
#include <format>
#include <memory>
#include <tuple>
#include <utility>

#include <verifier/SmtLib.hpp>
#include <verifier/Z3Solver.hpp>

namespace endo::verifier
{

namespace
{
    constexpr auto Script = "question.smt2";
} // namespace

Z3Solver::Z3Solver(std::string program,
                   std::string identity,
                   RunProgram run,
                   core::platform::FileSystem const& files,
                   std::filesystem::path folder,
                   SolverLimits limits):
    _program { std::move(program) },
    _identity { std::move(identity) },
    _run { std::move(run) },
    _files { files },
    _folder { std::move(folder) },
    _limits { limits }
{
}

Z3Solver::~Z3Solver()
{
    std::ignore = _files.remove(_folder / Script);
    std::ignore = _files.remove(_folder);
}

std::expected<std::unique_ptr<Z3Solver>, SolverError> Z3Solver::open(std::string program,
                                                                     RunProgram run,
                                                                     core::platform::FileSystem const& files,
                                                                     std::filesystem::path folder,
                                                                     SolverLimits limits)
{
    // It says `Z3 version 5.5.0 - 64 bit`.
    auto const said = run(program, std::array { std::string { "--version" } });
    if (!said || !said->starts_with("Z3 version "))
        return std::unexpected(SolverError::NotFound);
    auto identity = said->substr(0, said->find_first_of("\r\n"));
    return std::unique_ptr<Z3Solver> { new Z3Solver {
        std::move(program), std::move(identity), std::move(run), files, std::move(folder), limits } };
}

std::expected<Verdict, SolverError> Z3Solver::decide(Terms const& terms, Question const& question)
{
    auto const path = _folder / Script;
    if (!_files.writeFile(path, toSmtLib(terms, question, _limits)))
        return std::unexpected(SolverError::NotRun);
    // The limit of steps alone does not end every question.
    auto const output = _run(_program, std::array { std::format("-T:{}", _limits.seconds), path.string() });
    if (!output)
        return std::unexpected(SolverError::NotRun);
    return readAnswer(terms, question, *output);
}

} // namespace endo::verifier
