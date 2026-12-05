// SPDX-License-Identifier: Apache-2.0
#include "Process.hpp"

#include <platform/EnvironmentBlock.hpp>
#if !defined(_WIN32)
    #include <platform/posix/EnvironmentAccess.hpp>
#endif

#if !defined(_WIN32)
    #include <algorithm>
    #include <cerrno>
    #include <csignal>
    #include <ranges>
    #include <string>

    #include <sys/wait.h>

    #include <fcntl.h>
    #include <termios.h>
    #include <unistd.h>
    #if defined(__linux__)
        #include <linux/close_range.h>
    #endif
#endif

namespace endo::platform
{

#if !defined(_WIN32)

PosixProcessManager& PosixProcessManager::instance()
{
    static PosixProcessManager pm;
    return pm;
}

std::expected<core::platform::ProcessId, core::platform::PlatformError> PosixProcessManager::spawn(
    SpawnConfig const& config)
{
    std::vector<char const*> argv;
    argv.reserve(config.arguments.size() + 2);
    argv.push_back(config.program.c_str());
    for (auto const& arg: config.arguments)
        argv.push_back(arg.c_str());
    argv.push_back(nullptr);

    // The merged environment is built before fork() so the child allocates nothing.
    std::vector<std::string> mergedEnv;
    std::vector<char*> envp;
    if (!config.environmentOverlay.empty())
    {
        std::vector<std::string> baseEnv;
        if (auto const* const inherited = processEnvironmentBlock(); inherited != nullptr)
        {
            auto const entries = std::views::iota(0uz)
                                 | std::views::transform([inherited](size_t i) { return inherited[i]; })
                                 | std::views::take_while([](char const* entry) { return entry != nullptr; });
            for (char const* entry: entries)
                baseEnv.emplace_back(entry);
        }
        mergedEnv = mergeEnvironment(baseEnv, config.environmentOverlay, EnvNameCase::Sensitive);
        envp.reserve(mergedEnv.size() + 1);
        for (auto& entry: mergedEnv)
            envp.push_back(entry.data());
        envp.push_back(nullptr);
    }

    core::platform::ProcessId const pid = fork();
    if (pid == -1)
        return std::unexpected(core::platform::PlatformError::ForkFailed);

    if (pid == 0)
    {
        // Child process

        // Unblock signals that the shell blocked for signalfd.
        // Child processes need to receive job control signals (e.g., SIGTSTP from Ctrl+Z)
        // and SIGINT (Ctrl+C). The signal mask is inherited across fork() and preserved across exec().
        sigset_t mask {};
        sigemptyset(&mask);
        sigaddset(&mask, SIGCHLD);
        sigaddset(&mask, SIGTSTP);
        sigaddset(&mask, SIGCONT);
        sigaddset(&mask, SIGINT);
        sigprocmask(SIG_UNBLOCK, &mask, nullptr);

        // Reset signals to default behavior.
        // SIGINT: Interrupt (Ctrl+C) - child should be interruptible
        // SIGTSTP: Terminal stop (Ctrl+Z)
        // SIGTTIN: Background process reading from terminal
        // SIGTTOU: Background process writing to terminal
        signal(SIGINT, SIG_DFL);
        signal(SIGTSTP, SIG_DFL);
        signal(SIGTTIN, SIG_DFL);
        signal(SIGTTOU, SIG_DFL);

        if (config.processGroup.has_value())
            setpgid(0, config.processGroup.value());

        if (config.stdinFd != core::platform::InvalidHandle && config.stdinFd != STDIN_FILENO)
            dup2(config.stdinFd, STDIN_FILENO);
        if (config.stdoutFd != core::platform::InvalidHandle && config.stdoutFd != STDOUT_FILENO)
            dup2(config.stdoutFd, STDOUT_FILENO);
        if (config.stderrFd != core::platform::InvalidHandle && config.stderrFd != STDERR_FILENO)
            dup2(config.stderrFd, STDERR_FILENO);

        if (config.closeExtraFds)
        {
            if (config.keepOpenFds.empty())
                closeExtraHandles();
            else
                closeExtraHandlesExcept(config.keepOpenFds);
        }

        if (!envp.empty())
            setProcessEnvironmentBlock(envp.data());
        execvp(config.program.c_str(), const_cast<char* const*>(argv.data()));
        _exit(EXIT_FAILURE);
    }

    // Parent process — also set child's process group to eliminate race condition.
    // Both parent and child call setpgid(); whichever runs first wins, the other
    // harmlessly fails with EACCES (child already exec'd) or ESRCH.
    if (config.processGroup.has_value())
    {
        pid_t const pgid = config.processGroup.value() == 0 ? pid : config.processGroup.value();
        setpgid(pid, pgid);
    }

    return pid;
}

std::expected<WaitResult, core::platform::PlatformError> PosixProcessManager::wait(
    core::platform::ProcessId pid, WaitFlags flags)
{
    int waitFlags = 0;
    if (flags.test(WaitFlag::NoHang))
        waitFlags |= WNOHANG;
    if (flags.test(WaitFlag::Untraced))
        waitFlags |= WUNTRACED;

    int wstatus = 0;
    pid_t const waitResult = waitpid(pid, &wstatus, waitFlags);

    if (waitResult == -1)
        return std::unexpected(core::platform::PlatformError::WaitFailed);

    if (waitResult == 0 && flags.test(WaitFlag::NoHang))
    {
        // No state change yet (WNOHANG case)
        WaitResult result;
        result.exitCode = -1; // Indicate no change
        return result;
    }

    WaitResult result;
    if (WIFEXITED(wstatus))
    {
        result.exitCode = WEXITSTATUS(wstatus);
    }
    else if (WIFSIGNALED(wstatus))
    {
        result.signaled = true;
        result.signal = WTERMSIG(wstatus);
        result.exitCode = 128 + result.signal;
    }
    else if (WIFSTOPPED(wstatus))
    {
        result.stopped = true;
        result.signal = WSTOPSIG(wstatus);
    }
    return result;
}

std::expected<std::optional<std::pair<core::platform::ProcessId, WaitResult>>, core::platform::PlatformError>
PosixProcessManager::waitPgid(core::platform::ProcessId pgid, WaitFlags flags)
{
    int waitFlags = 0;
    if (flags.test(WaitFlag::NoHang))
        waitFlags |= WNOHANG;
    if (flags.test(WaitFlag::Untraced))
        waitFlags |= WUNTRACED;

    int wstatus = 0;
    pid_t const result = waitpid(-pgid, &wstatus, waitFlags);

    if (result == -1)
    {
        if (errno == ECHILD)
            return std::nullopt; // No children in this process group
        return std::unexpected(core::platform::PlatformError::WaitFailed);
    }

    if (result == 0)
        return std::nullopt; // No state change (WNOHANG)

    WaitResult waitResult;
    if (WIFEXITED(wstatus))
    {
        waitResult.exitCode = WEXITSTATUS(wstatus);
    }
    else if (WIFSIGNALED(wstatus))
    {
        waitResult.signaled = true;
        waitResult.signal = WTERMSIG(wstatus);
        waitResult.exitCode = 128 + waitResult.signal;
    }
    else if (WIFSTOPPED(wstatus))
    {
        waitResult.stopped = true;
        waitResult.signal = WSTOPSIG(wstatus);
    }

    return std::make_pair(static_cast<core::platform::ProcessId>(result), waitResult);
}

std::expected<void, core::platform::PlatformError> PosixProcessManager::sendSignal(
    core::platform::ProcessId pid, int signal)
{
    if (kill(pid, signal) == -1)
        return std::unexpected(core::platform::PlatformError::SignalFailed);
    return {};
}

std::expected<core::platform::ProcessId, core::platform::PlatformError> PosixProcessManager::
    getForegroundPgrp(core::platform::NativeHandle fd)
{
    pid_t const pgid = tcgetpgrp(fd);
    if (pgid == -1)
        return std::unexpected(core::platform::PlatformError::TerminalControlFailed);
    return static_cast<core::platform::ProcessId>(pgid);
}

std::expected<void, core::platform::PlatformError> PosixProcessManager::setForegroundPgrp(
    core::platform::NativeHandle fd, core::platform::ProcessId pgid)
{
    if (tcsetpgrp(fd, pgid) == -1)
        return std::unexpected(core::platform::PlatformError::TerminalControlFailed);
    return {};
}

std::expected<core::platform::NativeHandle, core::platform::PlatformError> PosixProcessManager::openFile(
    std::filesystem::path const& path, int flags, int mode)
{
    core::platform::NativeHandle const fd = open(path.c_str(), flags, mode);
    if (fd == core::platform::InvalidHandle)
        return std::unexpected(core::platform::PlatformError::IoError);
    return fd;
}

std::expected<core::platform::ProcessId, core::platform::PlatformError> PosixProcessManager::createSession()
{
    core::platform::ProcessId const sid = setsid();
    if (sid == core::platform::InvalidProcessId)
        return std::unexpected(core::platform::PlatformError::SessionCreationFailed);
    return sid;
}

std::expected<void, core::platform::PlatformError> PosixProcessManager::setProcessGroup(
    core::platform::ProcessId pid, core::platform::ProcessId pgid)
{
    if (setpgid(pid, pgid) == -1)
        return std::unexpected(core::platform::PlatformError::ProcessGroupFailed);
    return {};
}

std::expected<void, core::platform::PlatformError> PosixProcessManager::duplicateFd(
    core::platform::NativeHandle src, core::platform::NativeHandle dst)
{
    if (dup2(src, dst) == -1)
        return std::unexpected(core::platform::PlatformError::HandleDuplicationFailed);
    return {};
}

void PosixProcessManager::closeHandle(core::platform::NativeHandle handle) noexcept
{
    if (handle != core::platform::InvalidHandle)
        ::close(handle);
}

void PosixProcessManager::closeExtraHandles() noexcept
{
    #if defined(__linux__)
    close_range(STDERR_FILENO + 1, ~0U, 0);
    #else
    // Fallback for non-Linux: manually close FDs 3 and above
    int const maxFd = static_cast<int>(sysconf(_SC_OPEN_MAX));
    for (int fd = STDERR_FILENO + 1; fd < maxFd; ++fd)
        ::close(fd);
    #endif
}

void PosixProcessManager::closeExtraHandlesExcept(
    std::vector<core::platform::NativeHandle> const& keepOpen) noexcept
{
    int const maxFd = static_cast<int>(sysconf(_SC_OPEN_MAX));
    for (int fd = STDERR_FILENO + 1; fd < maxFd; ++fd)
    {
        bool const shouldKeep = std::ranges::find(keepOpen, fd) != keepOpen.end();
        if (!shouldKeep)
            ::close(fd);
    }
}

#endif // !_WIN32

} // namespace endo::platform
