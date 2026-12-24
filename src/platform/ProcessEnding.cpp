// SPDX-License-Identifier: Apache-2.0
#include <chrono>
#include <csignal>
#include <ranges>
#include <thread>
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

    /// How often a group is ended at most. On macOS a signal for a group misses a process that is just being
    /// created, so that one has to follow. The others reach everybody at once, and Linux does not say when
    /// only processes are left that have ended.
#if defined(__APPLE__)
    constexpr auto MostEndings = 50;
#else
    constexpr auto MostEndings = 1;
#endif

    /// Ends all that is left of a group.
    /// @param leader Has ended, and nobody has waited for it yet.
    void endGroup(ProcessManager& manager, core::platform::ProcessId leader)
    {
        for (auto const round: std::views::iota(0, MostEndings))
        {
            if (round != 0)
                std::this_thread::sleep_for(std::chrono::milliseconds { 1 });
            // Fails if nobody is left, which is fine.
            if (!manager.sendSignal(groupOf(leader), SIGKILL))
                return;
        }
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
    if (reach == SignalReach::Group && rest == GroupRest::Ends)
        endGroup(manager, process);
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
