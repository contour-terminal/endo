// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/platform/PlatformError.hpp>
#include <core/platform/Types.hpp>

#include <chrono>
#include <cstdint>
#include <expected>
#include <optional>

#include <platform/Process.hpp>
#include <platform/WaitResult.hpp>

namespace endo::platform
{

/// Whom a signal for a process is meant for.
enum class SignalReach : std::uint8_t
{
    Process, ///< Only the process.
    Group,   ///< Its whole group, which it leads. Where there are no such groups, only the process.
};

/// How long programs may take to end after they were asked to.
inline constexpr auto EndPatience = std::chrono::seconds { 1 };

/// Sends a signal to a process that was started here and that nobody has waited for yet. It is no error if it
/// has just ended.
///
/// After `SIGTERM`, a stopped process also goes on, as it would not notice before.
/// @param manager Sends the signal.
/// @param process The process.
/// @param reach Whom to send it to.
/// @param signal The number of the signal.
void signalProcess(ProcessManager& manager, core::platform::ProcessId process, SignalReach reach, int signal);

/// What becomes of the rest of a group whose leader has ended.
enum class GroupRest : std::uint8_t
{
    GoesOn, ///< Nothing.
    Ends,   ///< It is ended by force.
};

/// Takes the result of a process that was seen to have ended with WaitFlag::KeepEnded.
///
/// This is the last moment to signal its group: after it, the number can belong to others.
/// @param manager Waits and sends the signal.
/// @param process The process.
/// @param reach Whether it leads a group.
/// @param rest What becomes of that group.
/// @return How the process ended.
[[nodiscard]] std::expected<WaitResult, core::platform::PlatformError> takeEnded(
    ProcessManager& manager, core::platform::ProcessId process, SignalReach reach, GroupRest rest);

/// Ends a process that was started here: asks it to end, and ends it by force if it takes too long.
class ProcessEnding
{
  public:
    /// @param manager Sends the signals; must outlive this object.
    /// @param process The process. Nobody may have waited for it yet.
    /// @param reach Whom to end.
    ProcessEnding(ProcessManager& manager, core::platform::ProcessId process, SignalReach reach) noexcept:
        _manager { &manager }, _process { process }, _reach { reach }
    {
    }

    /// Does what is due. To be called again and again until the process has ended.
    void proceed();

    /// Looks whether the process has ended. If proceed() was called, all that is left of its group ends with
    /// it.
    /// @return As ProcessManager::wait() with WaitFlag::NoHang.
    [[nodiscard]] std::expected<WaitResult, core::platform::PlatformError> look();

  private:
    ProcessManager* _manager; ///< Never null.
    core::platform::ProcessId _process;
    SignalReach _reach;
    std::optional<std::chrono::steady_clock::time_point> _asked; ///< When it was asked to end.
};

} // namespace endo::platform
