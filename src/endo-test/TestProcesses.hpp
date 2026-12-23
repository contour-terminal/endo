// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Environment.hpp>
#include <core/platform/Types.hpp>

#include <expected>
#include <filesystem>
#include <optional>
#include <set>
#include <string>
#include <utility>

#include <platform/Process.hpp>

namespace endo::test
{

/// Starts programs with some variables of the test. Without it, they would get all of those of endo-test, and
/// so the home directory of whoever runs the tests.
class TestProcesses final: public platform::ProcessManager
{
  public:
    /// @param manager Starts the programs; must outlive this object.
    /// @param variables The variables of the test; must outlive this object.
    /// @param names Which of them programs get. A variable that is given for one program counts more.
    TestProcesses(platform::ProcessManager& manager,
                  core::Environment const& variables,
                  std::set<std::string> names) noexcept:
        _manager { &manager }, _variables { &variables }, _names { std::move(names) }
    {
    }

    [[nodiscard]] std::expected<core::platform::ProcessId, core::platform::PlatformError> spawn(
        platform::SpawnConfig const& config) override;

    // All others are left to the other manager.
    [[nodiscard]] std::expected<platform::WaitResult, core::platform::PlatformError> wait(
        core::platform::ProcessId pid, platform::WaitFlags flags = {}) override;
    [[nodiscard]] std::expected<std::optional<std::pair<core::platform::ProcessId, platform::WaitResult>>,
                                core::platform::PlatformError>
    waitPgid(core::platform::ProcessId pgid, platform::WaitFlags flags) override;
    [[nodiscard]] std::expected<void, core::platform::PlatformError> sendSignal(core::platform::ProcessId pid,
                                                                                int signal) override;
    [[nodiscard]] std::optional<int> forcingInterrupt() const noexcept override;
    [[nodiscard]] std::expected<core::platform::ProcessId, core::platform::PlatformError> getForegroundPgrp(
        core::platform::NativeHandle fd) override;
    [[nodiscard]] std::expected<void, core::platform::PlatformError> setForegroundPgrp(
        core::platform::NativeHandle fd, core::platform::ProcessId pgid) override;
    [[nodiscard]] std::expected<core::platform::NativeHandle, core::platform::PlatformError> openFile(
        std::filesystem::path const& path, int flags, int mode = 0644) override;
    [[nodiscard]] std::expected<core::platform::ProcessId, core::platform::PlatformError> createSession()
        override;
    [[nodiscard]] std::expected<void, core::platform::PlatformError> setProcessGroup(
        core::platform::ProcessId pid, core::platform::ProcessId pgid) override;
    [[nodiscard]] std::expected<void, core::platform::PlatformError> duplicateFd(
        core::platform::NativeHandle src, core::platform::NativeHandle dst) override;
    void closeHandle(core::platform::NativeHandle handle) noexcept override;
    void closeExtraHandles() noexcept override;

  private:
    platform::ProcessManager* _manager;
    core::Environment const* _variables;
    std::set<std::string> _names;
};

} // namespace endo::test
