// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <chrono>
#include <filesystem>
#include <functional>
#include <string>

#include <agent/tools/ShellExecuteTool.hpp>
#include <platform/Process.hpp>

/// @file LineRunner.hpp
/// Runs what an agent proposes.

namespace endo::agentmode
{

/// Runs lines as if they were typed at the prompt, each in an Endo of its own: `endo -c LINE`.
///
/// So a line means what it means to the user, and what it does to its shell, such as `cd`, `let` or `exit`,
/// ends with it. It has no terminal: it reads nothing, and all that it writes is collected. This class asks
/// nobody. Whoever calls it has to have the permission.
class LineRunner
{
  public:
    /// @param processes Starts the shells; must outlive this object.
    /// @param endo The program of Endo.
    /// @param isCancelled Asked several times a second whether the line has to end. By the thread that calls
    ///                    run().
    LineRunner(platform::ProcessManager& processes,
               std::filesystem::path endo,
               std::function<bool()> isCancelled);

    /// Runs a line and waits for its end. If it takes too long or is cancelled, it ends with all programs
    /// that it has started.
    /// @param line One or more lines of Endo.
    /// @param timeout How long it may take.
    /// @return What it wrote, as UTF-8, and its exit code.
    [[nodiscard]] agent::ShellExecResult run(std::string const& line,
                                             std::chrono::milliseconds timeout) const;

  private:
    platform::ProcessManager* _processes; ///< Never null.
    std::filesystem::path _endo;
    std::function<bool()> _isCancelled;
};

} // namespace endo::agentmode
