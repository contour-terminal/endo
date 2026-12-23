// SPDX-License-Identifier: Apache-2.0
#include <csignal>
#include <tuple>

#include <platform/PosixCompat.hpp>
#include <platform/ProcessEnding.hpp>

namespace endo::platform
{

namespace
{
    /// What sendSignal() takes for a whole group.
    core::platform::ProcessId groupOf(core::platform::ProcessId leader)
    {
        return static_cast<core::platform::ProcessId>(-static_cast<std::int64_t>(leader));
    }

    void send(ProcessManager& manager, core::platform::ProcessId process, SignalReach reach, int signal)
    {
        // Windows knows such groups only to end them, and only if they were started as groups.
        if (reach == SignalReach::Process || !manager.sendSignal(groupOf(process), signal))
            std::ignore = manager.sendSignal(process, signal);
    }
} // namespace

void signalProcess(ProcessManager& manager, core::platform::ProcessId process, SignalReach reach, int signal)
{
    send(manager, process, reach, signal);
    if (signal == SIGTERM)
        send(manager, process, reach, SIGCONT);
}

std::expected<WaitResult, core::platform::PlatformError> takeEnded(ProcessManager& manager,
                                                                   core::platform::ProcessId process,
                                                                   SignalReach reach,
                                                                   GroupRest rest)
{
    // Fails if nobody is left, which is fine.
    if (reach == SignalReach::Group && rest == GroupRest::Ends)
        std::ignore = manager.sendSignal(groupOf(process), SIGKILL);
    return manager.wait(process);
}

std::expected<WaitResult, core::platform::PlatformError> ProcessEnding::look()
{
    auto const seen = _manager->wait(_process, WaitFlags { WaitFlag::NoHang } | WaitFlag::KeepEnded);
    if (!seen || seen->running)
        return seen;
    return takeEnded(*_manager, _process, _reach, _asked ? GroupRest::Ends : GroupRest::GoesOn);
}

void ProcessEnding::proceed()
{
    auto const now = std::chrono::steady_clock::now();
    if (!_asked)
    {
        _asked = now;
        signalProcess(*_manager, _process, _reach, SIGTERM);
    }
    else if (now - *_asked >= EndPatience)
    {
        signalProcess(*_manager, _process, _reach, SIGKILL);
    }
}

} // namespace endo::platform
