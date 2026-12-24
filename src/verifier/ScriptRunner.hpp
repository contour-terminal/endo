// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <memory>
#include <string>

namespace endo::verifier
{

/// A solver in this process that runs scripts of SMT-LIB 2.
class ScriptRunner
{
  public:
    ScriptRunner() = default;
    ScriptRunner(ScriptRunner const&) = delete;
    ScriptRunner(ScriptRunner&&) = delete;
    ScriptRunner& operator=(ScriptRunner const&) = delete;
    ScriptRunner& operator=(ScriptRunner&&) = delete;
    virtual ~ScriptRunner() = default;

    /// @return The name and version of the solver.
    [[nodiscard]] virtual std::string identity() const = 0;

    /// @param script A script. Nothing of those before is left.
    /// @return What the solver writes for it.
    [[nodiscard]] virtual std::string run(std::string const& script) = 0;
};

/// Loads a solver, or gives null if it is not there.
using LoadSolver = std::unique_ptr<ScriptRunner> (*)();

} // namespace endo::verifier
