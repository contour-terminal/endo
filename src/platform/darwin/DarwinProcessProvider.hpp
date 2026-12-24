// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <functional>
#include <optional>
#include <span>
#include <vector>

#include <sys/types.h>

#include <platform/ProcessProvider.hpp>

// Of <sys/proc_info.h>, which only macOS has: tools read this file on other systems too.
struct proc_bsdshortinfo;
struct proc_taskinfo;

namespace endo::platform
{

/// macOS implementation of ProcessProvider using libproc.
///
/// It asks for the numbers of the processes and then about each by itself. `sysctl(KERN_PROC_ALL)`, which
/// asks about all at once, stands in the kernel for as long as any process of the system is stuck there.
class DarwinProcessProvider final: public ProcessProvider
{
  public:
    /// What is asked of the system.
    struct SystemCalls
    {
        /// As proc_listallpids().
        /// @param table Where to write the numbers, or empty to ask only how many there are.
        /// @return How many there are, or were written; 0 or less if the system does not tell.
        std::function<int(std::span<pid_t> table)> list;

        /// @return 0 and what is known of a process, or the number of the error: ESRCH if it is gone. The
        ///         system cuts the name to 15 characters.
        std::function<int(pid_t pid, proc_bsdshortinfo& info)> describe;

        /// @return 0 and what a process uses, or the number of the error. The system tells a user only about
        ///         their own processes.
        std::function<int(pid_t pid, proc_taskinfo& info)> measure;
    };

    /// Asks this system.
    DarwinProcessProvider();

    /// @param calls Asks the system.
    explicit DarwinProcessProvider(SystemCalls calls);

    [[nodiscard]] std::vector<ProcessEntry> listProcesses() const override;

    [[nodiscard]] std::optional<std::vector<ProcessEntry>> listUnlessStopped(
        std::function<bool()> const& isStopped) const override;

  private:
    SystemCalls _calls; ///< Asks the system.
};

} // namespace endo::platform

// Backward-compatible alias
namespace endo
{
using endo::platform::DarwinProcessProvider;
} // namespace endo
