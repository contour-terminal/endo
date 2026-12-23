// SPDX-License-Identifier: Apache-2.0
#include "TestProcesses.hpp"

#include <algorithm>

namespace endo::test
{

using core::platform::NativeHandle;
using core::platform::PlatformError;
using core::platform::ProcessId;

std::expected<ProcessId, PlatformError> TestProcesses::spawn(platform::SpawnConfig const& config)
{
    auto changed = config;
    auto& overlay = changed.environmentOverlay;
    for (auto const& name: _names)
        if (!std::ranges::contains(
                config.environmentOverlay, name, &std::pair<std::string, std::string>::first))
            if (auto value = _variables->get(name))
                overlay.emplace_back(name, *std::move(value));
    return _manager->spawn(changed);
}

std::expected<platform::WaitResult, PlatformError> TestProcesses::wait(ProcessId pid,
                                                                       platform::WaitFlags flags)
{
    return _manager->wait(pid, flags);
}

std::expected<std::optional<std::pair<ProcessId, platform::WaitResult>>, PlatformError> TestProcesses::
    waitPgid(ProcessId pgid, platform::WaitFlags flags)
{
    return _manager->waitPgid(pgid, flags);
}

std::expected<void, PlatformError> TestProcesses::sendSignal(ProcessId pid, int signal)
{
    return _manager->sendSignal(pid, signal);
}

std::optional<int> TestProcesses::forcingInterrupt() const noexcept
{
    return _manager->forcingInterrupt();
}

std::expected<ProcessId, PlatformError> TestProcesses::getForegroundPgrp(NativeHandle fd)
{
    return _manager->getForegroundPgrp(fd);
}

std::expected<void, PlatformError> TestProcesses::setForegroundPgrp(NativeHandle fd, ProcessId pgid)
{
    return _manager->setForegroundPgrp(fd, pgid);
}

std::expected<NativeHandle, PlatformError> TestProcesses::openFile(std::filesystem::path const& path,
                                                                   int flags,
                                                                   int mode)
{
    return _manager->openFile(path, flags, mode);
}

std::expected<ProcessId, PlatformError> TestProcesses::createSession()
{
    return _manager->createSession();
}

std::expected<void, PlatformError> TestProcesses::setProcessGroup(ProcessId pid, ProcessId pgid)
{
    return _manager->setProcessGroup(pid, pgid);
}

std::expected<void, PlatformError> TestProcesses::duplicateFd(NativeHandle src, NativeHandle dst)
{
    return _manager->duplicateFd(src, dst);
}

void TestProcesses::closeHandle(NativeHandle handle) noexcept
{
    _manager->closeHandle(handle);
}

void TestProcesses::closeExtraHandles() noexcept
{
    _manager->closeExtraHandles();
}

} // namespace endo::test
