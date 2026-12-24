// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/platform/FileSystem.hpp>

#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>

#include <verifier/Solver.hpp>

namespace endo::verifier
{

/// Runs a program and gives what it wrote; nothing if it could not be run.
using RunProgram = std::function<std::optional<std::string>(std::string const& program,
                                                            std::span<std::string const> arguments)>;

/// Asks Z3, in a process of its own for each question.
class Z3Solver final: public Solver
{
  public:
    /// @param program Its path.
    /// @param run Runs it.
    /// @param files Where the scripts are written.
    /// @param folder A folder for them, which belongs to this object.
    /// @return The solver, or NotFound if the program does not say that it is Z3.
    [[nodiscard]] static std::expected<std::unique_ptr<Z3Solver>, SolverError> open(
        std::string program,
        RunProgram run,
        core::platform::FileSystem const& files,
        std::filesystem::path folder,
        SolverLimits limits = {});

    Z3Solver(Z3Solver const&) = delete;
    Z3Solver(Z3Solver&&) = delete;
    Z3Solver& operator=(Z3Solver const&) = delete;
    Z3Solver& operator=(Z3Solver&&) = delete;
    /// Removes the script, and the folder if nothing else is in it.
    ~Z3Solver() override;

    [[nodiscard]] std::string identity() const override { return _identity; }

    [[nodiscard]] std::expected<Verdict, SolverError> decide(Terms const& terms,
                                                             Question const& question) override;

  private:
    Z3Solver(std::string program,
             std::string identity,
             RunProgram run,
             core::platform::FileSystem const& files,
             std::filesystem::path folder,
             SolverLimits limits);

    std::string _program;
    std::string _identity;
    RunProgram _run;
    core::platform::FileSystem const& _files;
    std::filesystem::path _folder;
    SolverLimits _limits;
};

} // namespace endo::verifier
