// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

namespace endo::platform
{

/// Result of waiting for a process to complete.
struct WaitResult
{
    int exitCode = 0;       ///< Exit code of the process
    bool signaled = false;  ///< Whether the process was terminated by a signal
    bool stopped = false;   ///< Whether the process was stopped (SIGTSTP/SIGSTOP)
    int signal = 0;         ///< Signal number if signaled or stopped is true
    bool continued = false; ///< Whether a stopped process goes on; only with WaitFlag::Continued
    bool running = false;   ///< Whether nothing has changed yet; only with WaitFlag::NoHang. Any exit code is
                            ///< possible, on Windows also -1, so none of them can say this.

    /// When the process ended, for comparing it with others: later ones have larger numbers. 0 if the system
    /// does not tell, as on POSIX.
    std::uint64_t exitTime = 0;
};

} // namespace endo::platform

// Backward-compatible alias in the endo namespace
namespace endo
{
using endo::platform::WaitResult;
} // namespace endo
