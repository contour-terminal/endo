// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Flags.hpp>
#include <core/platform/PlatformError.hpp>
#include <core/platform/Types.hpp>

#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <platform/WaitResult.hpp>

namespace endo::platform
{

/// Environment variables set for one spawned process on top of the inherited environment, in order.
using EnvironmentOverlay = std::vector<std::pair<std::string, std::string>>;

/// Whether spawn() finds out that the system refuses the program.
enum class StartCheck : std::uint8_t
{
    /// It does, and so returns only once the program has started.
    Wait,

    /// It does not on POSIX, where the process then ends with exit code 1. For a program that has to share
    /// the time in which it starts with the next one, such as one in front of a `|`.
    Skip,
};

/// What Ctrl-Z does to a process whose group owns the terminal.
enum class SuspendKey : std::uint8_t
{
    Stops,   ///< It stops, unless the program decides otherwise.
    Ignored, ///< Nothing. For a program whose stop nobody would notice.
};

/// Configuration for spawning a new process.
struct SpawnConfig
{
    std::filesystem::path program;      ///< Path to the program to execute
    std::vector<std::string> arguments; ///< Command line arguments (excluding program name)
    core::platform::NativeHandle stdinFd =
        core::platform::InvalidHandle; ///< File descriptor/handle for stdin (InvalidHandle = standard)
    core::platform::NativeHandle stdoutFd =
        core::platform::InvalidHandle; ///< File descriptor/handle for stdout (InvalidHandle = standard)
    core::platform::NativeHandle stderrFd =
        core::platform::InvalidHandle; ///< File descriptor/handle for stderr (InvalidHandle = standard)
    /// Process group ID (0 for a new group), driving setpgid on POSIX. On Windows the group is a job object,
    /// so that `SIGTERM` and `SIGKILL` for it also end what its members have started, except for programs
    /// that were started with CREATE_BREAKAWAY_FROM_JOB; creating a new
    /// *console* process group (CREATE_NEW_PROCESS_GROUP) is controlled separately by
    /// @ref newConsoleProcessGroup.
    std::optional<core::platform::ProcessId> processGroup = std::nullopt;
    bool closeExtraFds = true; ///< Close file descriptors > 2 after fork
    /// Fds to keep open even with closeExtraFds. On Windows the child gets these and the three above, no
    /// others.
    std::vector<core::platform::NativeHandle> keepOpenFds;

    /// Variables overriding or extending the inherited environment for this child only.
    /// Empty (the default) inherits the environment unchanged.
    EnvironmentOverlay environmentOverlay;

    /// On Windows, create the child in a new console process group
    /// (CREATE_NEW_PROCESS_GROUP), shielding it from the console's Ctrl+C. Set this
    /// for background/detached jobs. Foreground jobs must leave this false so they
    /// share the shell's console group and receive the console's Ctrl+C. Ignored on
    /// POSIX, where process-group placement is driven by @ref processGroup.
    bool newConsoleProcessGroup = false;

    /// The terminal whose foreground the process group of the child becomes before spawn() waits for the
    /// program, which could otherwise read from the terminal too early. If the program cannot be started, the
    /// own process group gets it back. InvalidHandle leaves it to the caller; ignored on Windows.
    core::platform::NativeHandle foregroundTerminal = core::platform::InvalidHandle;

    /// Whether to find out that the system refuses the program.
    StartCheck startCheck = StartCheck::Wait;

    /// What Ctrl-Z does to the program. Has no effect on Windows.
    SuspendKey suspendKey = SuspendKey::Stops;

    /// Configures this spawn as a background/detached job: places the child in a new
    /// process group and, on Windows, a new console process group so it is shielded
    /// from the console's Ctrl+C. Keeps @ref processGroup and @ref
    /// newConsoleProcessGroup in lockstep so callers express background intent once.
    void markBackgroundGroup() noexcept
    {
        processGroup = 0;
        newConsoleProcessGroup = true;
    }
};

/// Flags for controlling wait behavior.
///
/// These flags can be combined using the | operator.
/// Example: WaitFlag::NoHang | WaitFlag::Untraced
enum class WaitFlag // NOLINT(performance-enum-size)
{
    None = 0,
    NoHang = 1 << 0,   ///< Return immediately if no state change (WNOHANG)
    Untraced = 1 << 1, ///< Also report stopped processes (WUNTRACED)
    /// Also report that a process goes on whose stop was reported (WCONTINUED). Only for wait(), and only
    /// together with NoHang: on macOS, a wait that has begun does not learn of it.
    Continued = 1 << 2,
    /// Leave a process that has ended for another wait(), so that the system does not give its number to
    /// others before. Not together with the two above. Only WaitResult::running says something then.
    KeepEnded = 1 << 3,
};

/// Type-safe flags for wait operations.
using WaitFlags = core::Flags<WaitFlag>;

/// Abstract interface for process management operations.
///
/// This interface abstracts platform-specific process operations, enabling
/// testability and potential cross-platform support.
class ProcessManager
{
  public:
    virtual ~ProcessManager() = default;

    /// Spawns a new process with the given configuration.
    ///
    /// @param config Process spawn configuration
    /// @return The PID of the spawned process on success, or an error: ProgramNotFound if there is no such
    ///         program, ExecFailed if the system refuses to run it (see also SpawnConfig::startCheck),
    ///         InvalidArgument on Windows if an argument cannot be passed (see buildCommandLine())
    [[nodiscard]] virtual std::expected<core::platform::ProcessId, core::platform::PlatformError> spawn(
        SpawnConfig const& config) = 0;

    /// Waits for a process to terminate or stop.
    ///
    /// @param pid Process ID to wait for
    /// @param flags Wait flags (default: blocking wait without stop detection)
    /// @return Wait result on success, or an error. With NoHang, WaitResult::running if nothing has changed.
    [[nodiscard]] virtual std::expected<WaitResult, core::platform::PlatformError> wait(
        core::platform::ProcessId pid, WaitFlags flags = {}) = 0;

    /// Non-blocking wait for any process in a process group.
    ///
    /// @param pgid Process group ID (negative pid waits for any in group)
    /// @param flags Wait flags (NoHang, Untraced)
    /// @return Optional pair of (pid, result) if a process changed state, nullopt if no change
    [[nodiscard]] virtual std::expected<std::optional<std::pair<core::platform::ProcessId, WaitResult>>,
                                        core::platform::PlatformError>
    waitPgid(core::platform::ProcessId pgid, WaitFlags flags) = 0;

    /// Sends a signal to a process or process group.
    ///
    /// @param pid Process ID (positive) or process group ID (negative)
    /// @param signal Signal number to send
    /// @return Success or an error
    [[nodiscard]] virtual std::expected<void, core::platform::PlatformError> sendSignal(
        core::platform::ProcessId pid, int signal) = 0;

    /// Sends a signal to all processes of a group.
    ///
    /// For the leaders 0 and 1, kill() would reach the group of endo itself or every process of the user. No
    /// job has such a leader, so nobody gets the signal then.
    /// @param leader The process whose number is that of the group.
    /// @param signal Signal number to send
    /// @return Success or an error, which is SignalFailed for such a leader.
    [[nodiscard]] std::expected<void, core::platform::PlatformError> signalGroup(
        core::platform::ProcessId leader, int signal)
    {
        // Windows has unsigned numbers of processes.
        auto const number = static_cast<std::int64_t>(leader);
        if (number <= 1)
            return std::unexpected(core::platform::PlatformError::SignalFailed);
        return sendSignal(static_cast<core::platform::ProcessId>(-number), signal);
    }

    /// With which Ctrl-C a user ends a program by force that gets them from endo and not from the terminal.
    ///
    /// On POSIX with none: SIGINT always arrives, and what comes of it is up to the program. On Windows with
    /// the second: a program need not notice any, since only Ctrl-Break reaches a group of its own, and that
    /// needs a console.
    /// @return The number of the press, counted from 1, or nothing.
    [[nodiscard]] virtual std::optional<int> forcingInterrupt() const noexcept { return std::nullopt; }

    /// Gets the foreground process group of a terminal.
    ///
    /// @param fd File descriptor of the terminal
    /// @return Process group ID on success, or an error
    [[nodiscard]] virtual std::expected<core::platform::ProcessId, core::platform::PlatformError>
    getForegroundPgrp(core::platform::NativeHandle fd) = 0;

    /// Sets the foreground process group of a terminal.
    ///
    /// @param fd File descriptor of the terminal
    /// @param pgid Process group ID to set as foreground
    /// @return Success or an error
    [[nodiscard]] virtual std::expected<void, core::platform::PlatformError> setForegroundPgrp(
        core::platform::NativeHandle fd, core::platform::ProcessId pgid) = 0;

    /// Opens a file with the specified flags and mode.
    ///
    /// @param path Path to the file
    /// @param flags Open flags (O_RDONLY, O_WRONLY, etc.)
    /// @param mode File mode for creation (default 0644)
    /// @return File descriptor/handle on success, or an error: FileNotFound, PermissionDenied, or IoError for
    ///         every other reason
    [[nodiscard]] virtual std::expected<core::platform::NativeHandle, core::platform::PlatformError> openFile(
        std::filesystem::path const& path, int flags, int mode = 0644) = 0;

    /// Creates a new session (becomes session leader).
    ///
    /// @return New session ID on success, or an error
    [[nodiscard]] virtual std::expected<core::platform::ProcessId, core::platform::PlatformError>
    createSession() = 0;

    /// Sets the process group for a process.
    ///
    /// @param pid Process ID (0 for current process)
    /// @param pgid Process group ID (0 for new group with pid as leader)
    /// @return Success or an error
    [[nodiscard]] virtual std::expected<void, core::platform::PlatformError> setProcessGroup(
        core::platform::ProcessId pid, core::platform::ProcessId pgid) = 0;

    /// Duplicates a file descriptor/handle.
    ///
    /// @param src Source file descriptor/handle
    /// @param dst Destination file descriptor/handle
    /// @return Success or an error
    [[nodiscard]] virtual std::expected<void, core::platform::PlatformError> duplicateFd(
        core::platform::NativeHandle src, core::platform::NativeHandle dst) = 0;

    /// Closes a file descriptor/handle.
    ///
    /// @param handle Handle to close
    virtual void closeHandle(core::platform::NativeHandle handle) noexcept = 0;

    /// Closes all file descriptors/handles above stderr.
    virtual void closeExtraHandles() noexcept = 0;
};

#ifdef _WIN32

/// Windows implementation of ProcessManager.
///
/// Uses CreateProcess for spawning, WaitForSingleObject for waiting,
/// and tracks process handles internally for lifecycle management.
/// Safe to use from several threads at once.
/// Defined in windows/WindowsProcess.cpp.
class WindowsProcessManager final: public ProcessManager
{
  public:
    /// Returns the singleton instance of WindowsProcessManager.
    [[nodiscard]] static WindowsProcessManager& instance();

    [[nodiscard]] std::expected<core::platform::ProcessId, core::platform::PlatformError> spawn(
        SpawnConfig const& config) override;
    [[nodiscard]] std::expected<WaitResult, core::platform::PlatformError> wait(
        core::platform::ProcessId pid, WaitFlags flags = {}) override;
    [[nodiscard]] std::expected<std::optional<std::pair<core::platform::ProcessId, WaitResult>>,
                                core::platform::PlatformError>
    waitPgid(core::platform::ProcessId pgid, WaitFlags flags) override;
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
    /// A process HANDLE, closed once nobody uses it any more.
    using ProcessHandle = std::shared_ptr<void>;

    /// @return The handle of a process that spawn() started and nobody has waited for yet, or null.
    [[nodiscard]] ProcessHandle handleOf(core::platform::ProcessId pid);

    /// Drops the handle of a process that has ended.
    void forget(core::platform::ProcessId pid, ProcessHandle const& process);

    /// A group of processes.
    struct Group
    {
        /// The process that the group is named after. As long as its handle is open, the system gives its
        /// number to no other. Null if it was not known when the group was made.
        ProcessHandle leader;
        std::shared_ptr<void> job;                      ///< The job object with what they start, or null.
        std::vector<core::platform::ProcessId> members; ///< Those that nobody has waited for yet.
    };

    /// Makes a process that is still suspended a member of its group.
    /// @param pid The process.
    /// @param process Its handle.
    /// @param group The group; 0 for a new one.
    void join(core::platform::ProcessId pid, ProcessHandle const& process, core::platform::ProcessId group);

    /// Ends all members of a group with everything that they have started in it.
    /// @param group The group.
    /// @return Success, or PlatformError::SignalFailed if there is no such group or nothing could be ended.
    [[nodiscard]] std::expected<void, core::platform::PlatformError> terminateGroup(
        core::platform::ProcessId group);

    std::mutex _mutex; ///< Guards the two maps. Never held while waiting.
    std::unordered_map<core::platform::ProcessId, ProcessHandle> _processHandles; ///< By PID.
    std::unordered_map<core::platform::ProcessId, Group>
        _groups; ///< By their leaders, while they have members.

    /// @brief Terminates a process by its tracked handle.
    ///
    /// Used as the delivery mechanism for SIGTERM/SIGKILL, and as the fallback for SIGINT
    /// when the target is not its own console process group (so CTRL_BREAK cannot be delivered
    /// to it individually).
    ///
    /// @param pid Process ID whose handle should be terminated.
    /// @return Success, or PlatformError::SignalFailed if the handle is unknown or termination fails.
    [[nodiscard]] auto terminateByHandle(core::platform::ProcessId pid)
        -> std::expected<void, core::platform::PlatformError>;
    /// @brief Suspends all threads of a process using Toolhelp32.
    [[nodiscard]] auto suspendProcess(core::platform::ProcessId pid)
        -> std::expected<void, core::platform::PlatformError>;
    /// @brief Resumes all threads of a process using Toolhelp32.
    [[nodiscard]] auto resumeProcess(core::platform::ProcessId pid)
        -> std::expected<void, core::platform::PlatformError>;
};
#else
/// POSIX implementation of ProcessManager.
class PosixProcessManager final: public ProcessManager
{
  public:
    /// Returns the singleton instance of PosixProcessManager.
    [[nodiscard]] static PosixProcessManager& instance();

    [[nodiscard]] std::expected<core::platform::ProcessId, core::platform::PlatformError> spawn(
        SpawnConfig const& config) override;
    [[nodiscard]] std::expected<WaitResult, core::platform::PlatformError> wait(
        core::platform::ProcessId pid, WaitFlags flags = {}) override;
    [[nodiscard]] std::expected<std::optional<std::pair<core::platform::ProcessId, WaitResult>>,
                                core::platform::PlatformError>
    waitPgid(core::platform::ProcessId pgid, WaitFlags flags) override;
    [[nodiscard]] std::expected<void, core::platform::PlatformError> sendSignal(core::platform::ProcessId pid,
                                                                                int signal) override;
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

    /// Closes all file descriptors > 2 except those in the keepOpen list.
    static void closeExtraHandlesExcept(std::vector<core::platform::NativeHandle> const& keepOpen) noexcept;
};
#endif

} // namespace endo::platform

// Backward-compatible aliases in the endo namespace
namespace endo
{
#if defined(_WIN32)
using endo::platform::WindowsProcessManager;
#else
using endo::platform::PosixProcessManager;
#endif
using endo::platform::ProcessManager;
using endo::platform::SpawnConfig;
using endo::platform::StartCheck;
using endo::platform::WaitFlag;
using endo::platform::WaitFlags;
} // namespace endo
