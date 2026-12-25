// SPDX-License-Identifier: Apache-2.0
#include "Process.hpp"

#include <platform/EnvironmentBlock.hpp>
#include <platform/KeptObject.hpp>
#include <platform/Pipe.hpp>
#if !defined(_WIN32)
    #include <platform/posix/DescriptorInheritance.hpp>
    #include <platform/posix/EnvironmentAccess.hpp>
#endif

#if !defined(_WIN32)
    #include <core/platform/UniqueFd.hpp>

    #include <algorithm>
    #include <array>
    #include <cerrno>
    #include <csignal>
    #include <filesystem>
    #include <format>
    #include <fstream>
    #include <iterator>
    #include <limits>
    #include <mutex>
    #include <optional>
    #include <ranges>
    #include <span>
    #include <string>
    #include <system_error>
    #include <utility>

    #include <sys/wait.h>

    #include <fcntl.h>
    #include <poll.h>
    #include <termios.h>
    #include <unistd.h>
    #if defined(__linux__)
        #include <sys/syscall.h>

        #include <linux/close_range.h>
        #include <platform/linux/ProcStatusParser.hpp>
    #endif
    #if defined(__APPLE__)
        #include <sys/proc.h>

        #include <libproc.h>
    #endif
#endif

namespace endo::platform
{

#if !defined(_WIN32)

namespace
{
    using core::platform::PlatformError;
    using core::platform::UniqueFd;

    /// How a child says why its program did not start: it writes `errno` into a pipe that closes by itself
    /// when the program starts.
    struct StartReport
    {
        UniqueFd reader; ///< For the parent.
        UniqueFd writer; ///< For the child. Above the standard descriptors, which the child replaces.
    };

    std::expected<StartReport, PlatformError> createStartReport()
    {
        auto const pipe = createPipe(O_CLOEXEC);
        if (!pipe)
            return std::unexpected(pipe.error());
        auto report =
            StartReport { .reader = UniqueFd { (*pipe)->releaseReader() },
                          .writer =
                              UniqueFd { fcntl((*pipe)->writer(), F_DUPFD_CLOEXEC, STDERR_FILENO + 1) } };
        if (!report.writer.isOpen())
            return std::unexpected(PlatformError::PipeCreationFailed);
        return report;
    }

    /// Holds back all signals for this thread, and for a child that it forks, as long as this lives.
    ///
    /// A child starts with the handlers of its parent. A Ctrl-C that reaches only the child, since that owns
    /// the terminal already, would run such a handler and be lost.
    class SignalsHeldBack
    {
      public:
        SignalsHeldBack() noexcept
        {
            auto all = sigset_t {};
            sigfillset(&all);
            pthread_sigmask(SIG_SETMASK, &all, &_before);
        }

        ~SignalsHeldBack() { pthread_sigmask(SIG_SETMASK, &_before, nullptr); }

        SignalsHeldBack(SignalsHeldBack const&) = delete;
        SignalsHeldBack(SignalsHeldBack&&) = delete;
        SignalsHeldBack& operator=(SignalsHeldBack const&) = delete;
        SignalsHeldBack& operator=(SignalsHeldBack&&) = delete;

        /// @return The signals that were held back before.
        [[nodiscard]] sigset_t const& before() const noexcept { return _before; }

      private:
        sigset_t _before {};
    };

    #if defined(__APPLE__)
    /// Closes what the system lists as open in this process, except the standard descriptors and @p keepOpen.
    /// The limit can be a million, and to try each number takes longer than all the rest of a start.
    ///
    /// Safe between fork and exec, as it allocates nothing.
    /// @return Whether all is closed. If not, each number has to be tried.
    bool closeListedHandlesExcept(std::span<core::platform::NativeHandle const> keepOpen) noexcept
    {
        auto open = std::array<proc_fdinfo, 256> {};
        while (true)
        {
            auto const size = proc_pidinfo(getpid(), PROC_PIDLISTFDS, 0, open.data(), sizeof(open));
            if (size <= 0)
                return false;
            auto const listed =
                std::span { open }.first(static_cast<std::size_t>(size) / sizeof(proc_fdinfo));
            auto hasClosed = false;
            for (auto const& each: listed)
                if (each.proc_fd > STDERR_FILENO && !std::ranges::contains(keepOpen, each.proc_fd))
                    hasClosed = ::close(each.proc_fd) == 0 || hasClosed;
            if (listed.size() < open.size())
                return true;
            // There can be more than the list has room for.
            if (!hasClosed)
                return false;
        }
    }
    #endif

    /// Whether the user has stopped @p pid.
    bool isStopped(core::platform::ProcessId pid)
    {
        auto info = siginfo_t {};
        return waitid(P_PID, static_cast<id_t>(pid), &info, WSTOPPED | WNOHANG | WNOWAIT) == 0
               && info.si_pid == pid;
    }

    /// Waits for the end of @p pid without taking it, see WaitFlag::KeepEnded.
    /// @param hang WNOHANG or 0.
    std::expected<WaitResult, PlatformError> waitKeeping(core::platform::ProcessId pid, int hang)
    {
        auto info = siginfo_t {};
        auto result = waitid(P_PID, static_cast<id_t>(pid), &info, WEXITED | WNOWAIT | hang);
        while (result == -1 && errno == EINTR)
            result = waitid(P_PID, static_cast<id_t>(pid), &info, WEXITED | WNOWAIT | hang);
        if (result == -1)
            return std::unexpected(PlatformError::WaitFailed);
        return WaitResult { .running = info.si_pid != pid };
    }

    // On a busy computer, macOS often loses what WCONTINUED should report, so only its process list is asked.
    #if defined(__APPLE__)
    constexpr auto ReportContinued = 0;
    #else
    constexpr auto ReportContinued = WCONTINUED;
    #endif

    /// Whether a child whose stop was reported goes on, although `waitpid` has nothing to say about it. That
    /// is so while it ends: a signal such as SIGTERM ends a stopped process, and until that is done the
    /// process is neither stopped nor continued nor ended for `waitpid`.
    [[nodiscard]] bool hasSilentlyContinued([[maybe_unused]] core::platform::ProcessId pid)
    {
    #if defined(__APPLE__)
        // This kind of question is also answered for processes of other users, such as those under `sudo`.
        auto info = proc_bsdshortinfo {};
        errno = 0;
        if (proc_pidinfo(pid, PROC_PIDT_SHORTBSDINFO, 0, &info, sizeof(info)) == sizeof(info))
            return info.pbsi_status != SSTOP;
        // One that is about to end is not in the list any more.
        return errno == ESRCH;
    #elif defined(__linux__)
        // The state changes before `kill` returns, so this is never older than the signal. If the file cannot
        // be read, as with `hidepid`, there is only what `waitpid` says.
        auto stream = std::ifstream { std::format("/proc/{}/stat", pid) };
        auto const state = parseStateFromStat(std::string { std::istreambuf_iterator<char> { stream }, {} });
        return state && *state != 'T' && *state != 't';
    #else
        return false;
    #endif
    }

    /// Waits until the program of a child has started.
    /// @return 0, or the `errno` that says why it did not start.
    int waitForStart(int reader, core::platform::ProcessId pid)
    {
        // Ctrl-Z can stop the child before its program starts. The caller has to learn that from wait().
        constexpr auto MillisecondsBetweenLooks = 50;
        while (true)
        {
            auto waiting = pollfd { .fd = reader, .events = POLLIN, .revents = 0 };
            auto const ready = poll(&waiting, 1, MillisecondsBetweenLooks);
            if (ready == 0 && isStopped(pid))
                return 0;
            if (ready <= 0)
                continue;
            auto reason = 0;
            auto const size = read(reader, &reason, sizeof(reason));
            if (size < 0 && errno == EINTR)
                continue;
            return std::cmp_equal(size, sizeof(reason)) ? reason : 0;
        }
    }

    /// Why the system could not open a file, as far as there is an error for it.
    PlatformError openErrorOf(int reason)
    {
        switch (reason)
        {
            case ENOENT: return PlatformError::FileNotFound;
            case EACCES:
            case EPERM: return PlatformError::PermissionDenied;
            default: return PlatformError::IoError;
        }
    }

    /// Makes @p source the descriptor @p target of this process, if it is one.
    void redirect(core::platform::NativeHandle source, core::platform::NativeHandle target)
    {
        if (source != core::platform::InvalidHandle && source != target)
            dup2(source, target);
    }

    /// Moves @p source away if it is a standard descriptor other than @p target, since that may be replaced
    /// before it is used, as in `2>&1 > file`.
    core::platform::NativeHandle outOfTheWay(core::platform::NativeHandle source,
                                             core::platform::NativeHandle target)
    {
        if (source == core::platform::InvalidHandle || source == target || source > STDERR_FILENO)
            return source;
        return fcntl(source, F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
    }

    /// What it means that the system refused a program. The interpreter of a script can be missing as well,
    /// with the same reason as if the script was.
    PlatformError startErrorOf(int reason, std::filesystem::path const& program)
    {
        auto ignored = std::error_code {};
        auto const isMissing = (reason == ENOENT || reason == ENOTDIR)
                               && (!program.has_parent_path() || !std::filesystem::exists(program, ignored));
        return isMissing ? PlatformError::ProgramNotFound : PlatformError::ExecFailed;
    }
} // namespace

PosixProcessManager& PosixProcessManager::instance()
{
    // Threads wait with it for processes until the very end, see Jobs.
    static auto& pm = makeKept<PosixProcessManager>();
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

    auto keepOpen = config.keepOpenFds;
    auto report = StartReport {};
    if (config.startCheck == StartCheck::Wait)
    {
        auto created = createStartReport();
        if (!created)
            return std::unexpected(created.error());
        report = *std::move(created);
        keepOpen.push_back(report.writer.get());
    }
    auto const reportFd = report.writer.get();

    auto heldBack = std::optional<SignalsHeldBack> { std::in_place };
    core::platform::ProcessId const pid = [] {
        auto const lock = std::scoped_lock { descriptorInheritanceMutex() };
        return fork();
    }();
    if (pid != 0)
        heldBack.reset();
    if (pid == -1)
        return std::unexpected(core::platform::PlatformError::ForkFailed);

    if (pid == 0)
    {
        // Child process

        // The parent does the same, but maybe only after the program has begun. One that reads from the
        // terminal then would be stopped, and on macOS its read would fail when it goes on. Signals are still
        // held back: the system asks nobody whether this process may take the terminal.
        if (config.processGroup.has_value())
        {
            auto const group = *config.processGroup == 0 ? getpid() : *config.processGroup;
            setpgid(0, group);
            // It is still in the group of the parent if the wanted one has ended already. That must not get
            // the terminal from here; the parent decides then.
            if (config.foregroundTerminal != core::platform::InvalidHandle && getpgrp() == group)
                tcsetpgrp(config.foregroundTerminal, group);
        }

        // Reset signals to default behavior.
        // SIGINT: Interrupt (Ctrl+C) - child should be interruptible
        // SIGTSTP: Terminal stop (Ctrl+Z)
        // SIGTTIN: Background process reading from terminal
        // SIGTTOU: Background process writing to terminal
        // SIGPIPE: Writing to a pipe that nobody reads, which ends the programs in front of `| head`
        signal(SIGINT, SIG_DFL);
        signal(SIGTSTP, config.suspendKey == SuspendKey::Ignored ? SIG_IGN : SIG_DFL);
        signal(SIGTTIN, SIG_DFL);
        signal(SIGTTOU, SIG_DFL);
        signal(SIGPIPE, SIG_DFL);

        // Only now, so that a signal that has come in the meantime does what it does to the program.
        // Some of them the shell blocked for signalfd. Child processes need to receive job control signals
        // (e.g., SIGTSTP from Ctrl+Z) and SIGINT (Ctrl+C). The signal mask is preserved across exec().
        auto mask = heldBack->before();
        for (auto const each: { SIGCHLD, SIGTSTP, SIGCONT, SIGINT, SIGPIPE })
            sigdelset(&mask, each);
        sigprocmask(SIG_SETMASK, &mask, nullptr);

        auto const input = outOfTheWay(config.stdinFd, STDIN_FILENO);
        auto const output = outOfTheWay(config.stdoutFd, STDOUT_FILENO);
        auto const errors = outOfTheWay(config.stderrFd, STDERR_FILENO);
        redirect(input, STDIN_FILENO);
        redirect(output, STDOUT_FILENO);
        redirect(errors, STDERR_FILENO);

        if (config.closeExtraFds)
            closeExtraHandlesExcept(keepOpen);

        if (!envp.empty())
            setProcessEnvironmentBlock(envp.data());
        execvp(config.program.c_str(), const_cast<char* const*>(argv.data()));
        auto const reason = errno;
        if (reportFd != core::platform::InvalidHandle) [[maybe_unused]]
            auto const written = write(reportFd, &reason, sizeof(reason));
        _exit(EXIT_FAILURE);
    }

    // Parent process — also set child's process group to eliminate race condition.
    // Both parent and child call setpgid(); whichever runs first wins, the other
    // harmlessly fails with EACCES (child already exec'd) or ESRCH.
    if (config.processGroup.has_value())
    {
        pid_t const pgid = config.processGroup.value() == 0 ? pid : config.processGroup.value();
        setpgid(pid, pgid);
        if (config.foregroundTerminal != core::platform::InvalidHandle)
            tcsetpgrp(config.foregroundTerminal, pgid);
    }

    if (config.startCheck == StartCheck::Skip)
        return pid;
    report.writer.reset();
    auto const reason = waitForStart(report.reader.get(), pid);
    if (reason == 0)
        return pid;

    while (waitpid(pid, nullptr, 0) == -1 && errno == EINTR)
        ;
    if (config.processGroup.has_value() && config.foregroundTerminal != core::platform::InvalidHandle)
        tcsetpgrp(config.foregroundTerminal, getpgrp());
    return std::unexpected(startErrorOf(reason, config.program));
}

std::expected<WaitResult, core::platform::PlatformError> PosixProcessManager::wait(
    core::platform::ProcessId pid, WaitFlags flags)
{
    if (flags.test(WaitFlag::KeepEnded))
        return waitKeeping(pid, flags.test(WaitFlag::NoHang) ? WNOHANG : 0);

    int waitFlags = 0;
    if (flags.test(WaitFlag::NoHang))
        waitFlags |= WNOHANG;
    if (flags.test(WaitFlag::Untraced))
        waitFlags |= WUNTRACED;
    if (flags.test(WaitFlag::Continued))
        waitFlags |= ReportContinued;

    int wstatus = 0;
    auto waitResult = waitpid(pid, &wstatus, waitFlags);
    // A signal such as Ctrl-C can interrupt it, which says nothing about the child.
    while (waitResult == -1 && errno == EINTR)
        waitResult = waitpid(pid, &wstatus, waitFlags);

    if (waitResult == -1)
        return std::unexpected(core::platform::PlatformError::WaitFailed);

    if (waitResult == 0 && flags.test(WaitFlag::NoHang))
    {
        if (flags.test(WaitFlag::Continued) && hasSilentlyContinued(pid))
            return WaitResult { .continued = true };
        // No state change yet (WNOHANG case)
        return WaitResult { .running = true };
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
    else if (WIFCONTINUED(wstatus))
    {
        result.continued = true;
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
        return std::unexpected(openErrorOf(errno));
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
    closeExtraHandlesExcept({});
}

void PosixProcessManager::closeExtraHandlesExcept(
    std::vector<core::platform::NativeHandle> const& keepOpen) noexcept
{
    #if defined(__linux__)
    // Closes the ranges between those to keep, in ascending order. The limit can be a billion there, too many
    // to close one by one.
    constexpr auto Last = std::numeric_limits<unsigned>::max();
    auto first = unsigned { STDERR_FILENO + 1 };
    while (true)
    {
        auto kept = Last;
        for (auto const fd: keepOpen)
            if (std::cmp_greater_equal(fd, first))
                kept = std::min(kept, static_cast<unsigned>(fd));
        if (kept > first)
            // The call itself: glibc has a function for it, and musl none.
            ::syscall(SYS_close_range, first, kept == Last ? Last : kept - 1, 0U);
        if (kept == Last)
            return;
        first = kept + 1;
    }
    #else
        #if defined(__APPLE__)
    if (closeListedHandlesExcept(keepOpen))
        return;
        #endif
    int const maxFd = static_cast<int>(sysconf(_SC_OPEN_MAX));
    for (int fd = STDERR_FILENO + 1; fd < maxFd; ++fd)
    {
        bool const shouldKeep = std::ranges::find(keepOpen, fd) != keepOpen.end();
        if (!shouldKeep)
            ::close(fd);
    }
    #endif
}

#endif // !_WIN32

} // namespace endo::platform
