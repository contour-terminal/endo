// SPDX-License-Identifier: Apache-2.0
#include <csignal>
#include <tuple>

#include <platform/PosixCompat.hpp>
#include <platform/ProcessEnding.hpp>

namespace endo::platform
{

namespace
{
    void send(ProcessManager& manager, core::platform::ProcessId process, SignalReach reach, int signal)
    {
        // This is what sendSignal() takes for a whole group.
        auto const group = static_cast<core::platform::ProcessId>(-static_cast<std::int64_t>(process));
        // Windows has no such groups.
        if (reach == SignalReach::Process || !manager.sendSignal(group, signal))
            std::ignore = manager.sendSignal(process, signal);
    }
} // namespace

void signalProcess(ProcessManager& manager, core::platform::ProcessId process, SignalReach reach, int signal)
{
    send(manager, process, reach, signal);
    if (signal == SIGTERM)
        send(manager, process, reach, SIGCONT);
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
