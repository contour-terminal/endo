// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <mutex>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

#include <platform/EnvironmentBlock.hpp>
#include <platform/KeptObject.hpp>
#include <platform/PosixCompat.hpp>
#include <platform/Process.hpp>
#include <platform/windows/ChildProcess.hpp>
#include <platform/windows/CommandLine.hpp>
#include <platform/windows/HandleInheritance.hpp>

#if defined(_WIN32)
    #include <core/Utf8Path.hpp>

    #include <cstdint>
    #include <memory>
    #include <optional>
    #include <utility>

    #include <fcntl.h>
    #include <windows.h>
    // windows.h must precede tlhelp32.h; endo's own Types.hpp used to include it before this file did.
    #include <tlhelp32.h>

namespace endo::platform
{

namespace
{
    [[nodiscard]] std::string wideToUtf8(std::wstring_view w)
    {
        if (w.empty())
            return {};
        auto const size = WideCharToMultiByte(
            CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
        auto out = std::string(static_cast<size_t>(size), '\0');
        WideCharToMultiByte(
            CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), size, nullptr, nullptr);
        return out;
    }

    /// Builds the UTF-16 environment block (`entry\0...\0\0`) of this process merged with the overlay.
    [[nodiscard]] std::wstring buildEnvironmentBlock(EnvironmentOverlay const& overlay)
    {
        auto baseEnv = std::vector<std::string> {};
        if (auto* const strings = GetEnvironmentStringsW(); strings != nullptr)
        {
            // The block is `entry\0entry\0\0`, or a lone `\0` when empty: it ends at the first NUL
            // that starts it or follows another NUL. Splitting what precedes that NUL by NUL
            // yields the entries.
            auto const blockEnd = *std::ranges::find_if(std::views::iota(0uz), [strings](size_t i) {
                return strings[i] == L'\0' && (i == 0 || strings[i - 1] == L'\0');
            });
            auto const entries = std::wstring_view { strings, blockEnd == 0 ? 0 : blockEnd - 1 };
            for (auto const entry: entries | std::views::split(L'\0'))
                baseEnv.push_back(wideToUtf8(std::wstring_view { entry }));
            FreeEnvironmentStringsW(strings);
        }

        auto block = std::wstring {};
        for (auto const& entry: mergeEnvironment(baseEnv, overlay, EnvNameCase::Insensitive))
        {
            block += utf8ToWide(entry);
            block += L'\0';
        }
        block += L'\0';
        return block;
    }

    /// Why the system could not open a file, as far as there is an error for it.
    core::platform::PlatformError openErrorOf(DWORD reason)
    {
        using enum core::platform::PlatformError;
        switch (reason)
        {
            case ERROR_FILE_NOT_FOUND:
            case ERROR_PATH_NOT_FOUND: return FileNotFound;
            case ERROR_ACCESS_DENIED: return PermissionDenied;
            default: return IoError;
        }
    }

    /// What a process ended with.
    WaitResult resultOf(HANDLE process)
    {
        auto exitCode = DWORD { 0 };
        GetExitCodeProcess(process, &exitCode);
        auto creation = FILETIME {};
        auto exit = FILETIME {};
        auto kernel = FILETIME {};
        auto user = FILETIME {};
        // Without an answer, the time stays 0.
        GetProcessTimes(process, &creation, &exit, &kernel, &user);
        return WaitResult { .exitCode = static_cast<int>(exitCode),
                            .exitTime = (std::uint64_t { exit.dwHighDateTime } << 32U) | exit.dwLowDateTime };
    }
} // namespace

WindowsProcessManager& WindowsProcessManager::instance()
{
    // Threads wait with it for processes until the very end, see Jobs.
    static auto& pm = makeKept<WindowsProcessManager>();
    return pm;
}

std::expected<core::platform::ProcessId, core::platform::PlatformError> WindowsProcessManager::spawn(
    SpawnConfig const& config)
{
    auto const commandLine = buildCommandLine(
        commandLineName(config.program.native(), core::pathToUtf8(config.program)), config.arguments);
    if (!commandLine)
        return std::unexpected(commandLine.error());
    // Without it, Windows takes the program from the command line, and adds `.exe` if it has no extension.
    auto application = std::optional<std::wstring> {};
    if (commandLine->reader == CommandLineReader::CommandProcessor)
    {
        if (GetFileAttributesW(config.program.c_str()) == INVALID_FILE_ATTRIBUTES)
            return std::unexpected(core::platform::PlatformError::ProgramNotFound);
        application = commandProcessorPath();
        if (!application)
            return std::unexpected(core::platform::PlatformError::ExecFailed);
    }
    auto wideCommandLine = utf8ToWide(commandLine->text);

    DWORD flags = CREATE_UNICODE_ENVIRONMENT;
    if (config.newConsoleProcessGroup)
        flags |= CREATE_NEW_PROCESS_GROUP;
    // Until it is in the job object of its group: what it starts before that would not be in there.
    if (config.processGroup)
        flags |= CREATE_SUSPENDED;

    auto envBlock = std::wstring {};
    if (!config.environmentOverlay.empty())
        envBlock = buildEnvironmentBlock(config.environmentOverlay);
    void* const envPtr = envBlock.empty() ? nullptr : envBlock.data();

    PROCESS_INFORMATION pi {};
    auto const err = [&]() -> DWORD {
        // The copies for this child must not reach one that is started without a list.
        auto const lock = std::scoped_lock { handleInheritanceMutex() };

        // Only these reach the child. It would otherwise hold the ends of pipes between other programs open,
        // whose readers then wait for it.
        auto handles = ChildHandles {};
        auto const childHandle = [&](core::platform::NativeHandle handle, DWORD standard) {
            return handles.addCopy(handle == core::platform::InvalidHandle ? GetStdHandle(standard) : handle);
        };
        auto startup = STARTUPINFOEXW {};
        startup.StartupInfo.cb = sizeof(startup);
        startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        startup.StartupInfo.hStdInput = childHandle(config.stdinFd, STD_INPUT_HANDLE);
        startup.StartupInfo.hStdOutput = childHandle(config.stdoutFd, STD_OUTPUT_HANDLE);
        startup.StartupInfo.hStdError = childHandle(config.stderrFd, STD_ERROR_HANDLE);
        for (auto const handle: config.keepOpenFds)
            handles.add(handle);

        auto attributes = AttributeList {};
        auto const inherited = handles.all();
        if (!inherited.empty())
        {
            if (!attributes.setHandles(inherited))
                return GetLastError();
            startup.lpAttributeList = attributes.get();
        }
        auto const started = CreateProcessW(application ? application->c_str() : nullptr,
                                            wideCommandLine.data(),
                                            nullptr,
                                            nullptr,
                                            inherited.empty() ? FALSE : TRUE,
                                            flags | EXTENDED_STARTUPINFO_PRESENT,
                                            envPtr,
                                            nullptr,
                                            &startup.StartupInfo,
                                            &pi);
        return started != 0 ? ERROR_SUCCESS : GetLastError();
    }();
    if (err != ERROR_SUCCESS)
    {
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND)
            return std::unexpected(core::platform::PlatformError::ProgramNotFound);
        return std::unexpected(core::platform::PlatformError::ExecFailed);
    }

    auto const pid = pi.dwProcessId;
    auto const thread = std::unique_ptr<void, HandleCloser> { pi.hThread };
    auto const process = ProcessHandle { pi.hProcess, HandleCloser {} };
    {
        auto const lock = std::scoped_lock { _mutex };
        _processHandles.insert_or_assign(pid, process);
        if (config.processGroup)
            join(pid, process, *config.processGroup);
    }
    if (config.processGroup && ResumeThread(thread.get()) == static_cast<DWORD>(-1))
    {
        TerminateProcess(process.get(), 1);
        forget(pid, process);
        return std::unexpected(core::platform::PlatformError::ExecFailed);
    }
    return pid;
}

void WindowsProcessManager::join(core::platform::ProcessId pid,
                                 ProcessHandle const& process,
                                 core::platform::ProcessId group)
{
    auto const [found, isNew] = _groups.try_emplace(group == 0 ? pid : group);
    auto& joined = found->second;
    if (isNew)
    {
        if (found->first == pid)
            joined.leader = process;
        // Without JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE, closing it ends nobody, so what a program leaves in the
        // background goes on.
        if (auto* const job = CreateJobObjectW(nullptr, nullptr); job != nullptr)
        {
            joined.job = std::shared_ptr<void> { job, HandleCloser {} };
            // A program may start another one outside of the group if it asks for that, as with setsid() on
            // POSIX. Installers and browsers do, and would get an error. Without this limit the job still
            // works.
            auto limits = JOBOBJECT_EXTENDED_LIMIT_INFORMATION {};
            limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_BREAKAWAY_OK;
            SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
        }
    }
    // If this fails, terminateGroup() still ends the process itself.
    if (joined.job)
        AssignProcessToJobObject(joined.job.get(), process.get());
    joined.members.push_back(pid);
}

std::expected<WaitResult, core::platform::PlatformError> WindowsProcessManager::wait(
    core::platform::ProcessId pid, WaitFlags flags)
{
    // A copy, so that the handle stays open while this waits, whatever other threads do.
    auto const process = handleOf(pid);
    if (!process)
        return std::unexpected(core::platform::PlatformError::WaitFailed);

    auto const waitResult = WaitForSingleObject(process.get(), flags.test(WaitFlag::NoHang) ? 0 : INFINITE);
    if (waitResult == WAIT_TIMEOUT)
        return WaitResult { .running = true };
    if (waitResult != WAIT_OBJECT_0)
        return std::unexpected(core::platform::PlatformError::WaitFailed);

    auto const result = resultOf(process.get());
    if (!flags.test(WaitFlag::KeepEnded))
        forget(pid, process);
    return result;
}

WindowsProcessManager::ProcessHandle WindowsProcessManager::handleOf(core::platform::ProcessId pid)
{
    auto const lock = std::scoped_lock { _mutex };
    auto const found = _processHandles.find(pid);
    return found == _processHandles.end() ? nullptr : found->second;
}

void WindowsProcessManager::forget(core::platform::ProcessId pid, ProcessHandle const& process)
{
    auto const lock = std::scoped_lock { _mutex };
    // Another thread can have waited for the same process, and its number can belong to a new one since.
    if (auto const found = _processHandles.find(pid);
        found != _processHandles.end() && found->second == process)
    {
        _processHandles.erase(found);
        std::erase_if(_groups, [pid](auto& entry) {
            auto& members = entry.second.members;
            return std::erase(members, pid) != 0 && members.empty();
        });
    }
}

std::expected<std::optional<std::pair<core::platform::ProcessId, WaitResult>>, core::platform::PlatformError>
WindowsProcessManager::waitPgid(core::platform::ProcessId pgid, WaitFlags flags)
{
    auto processes = std::vector<ProcessHandle> {};
    auto pids = std::vector<core::platform::ProcessId> {};
    {
        auto const lock = std::scoped_lock { _mutex };
        auto const group = _groups.find(pgid);
        if (group == _groups.end())
            return std::nullopt;
        for (auto const member: group->second.members)
        {
            if (auto const found = _processHandles.find(member); found != _processHandles.end())
            {
                processes.push_back(found->second);
                pids.push_back(member);
            }
        }
    }
    if (processes.empty())
        return std::nullopt;

    auto handles = std::vector<HANDLE> {};
    for (auto const& process: processes)
        handles.push_back(process.get());
    auto const waitResult = WaitForMultipleObjects(static_cast<DWORD>(handles.size()),
                                                   handles.data(),
                                                   FALSE,
                                                   flags.test(WaitFlag::NoHang) ? 0 : INFINITE);
    if (waitResult == WAIT_TIMEOUT)
        return std::nullopt;
    if (waitResult >= WAIT_OBJECT_0 + handles.size())
        return std::unexpected(core::platform::PlatformError::WaitFailed);

    auto const index = waitResult - WAIT_OBJECT_0;
    auto const result = resultOf(handles[index]);
    forget(pids[index], processes[index]);
    return std::pair { pids[index], result };
}

std::expected<void, core::platform::PlatformError> WindowsProcessManager::sendSignal(
    core::platform::ProcessId pid, int signal)
{
    if (signal == SIGINT)
    {
        // CTRL_C reaches no process group but the own one: the call succeeds, but the group never hears
        // of it. CTRL_BREAK does. This succeeds for a
        // child created in its own group (CREATE_NEW_PROCESS_GROUP). A foreground child
        // that shares the shell's console group is not a group leader, so the event cannot
        // be targeted at it individually; fall back to terminating it by handle so callers
        // like `timeout --foreground -s INT` still stop the command.
        if (GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT, pid))
            return {};
        return terminateByHandle(pid);
    }

    if (signal == SIGTERM || signal == SIGKILL)
    {
        // A negative number stands for a group. The type has no sign, so it is a very large one here.
        auto const group = static_cast<core::platform::ProcessId>(-static_cast<std::int64_t>(pid));
        if (terminateGroup(group))
            return {};
        return terminateByHandle(pid);
    }

    if (signal == SIGTSTP)
        return suspendProcess(pid);

    if (signal == SIGCONT)
        return resumeProcess(pid);

    return {};
}

std::optional<int> WindowsProcessManager::forcingInterrupt() const noexcept
{
    return 2;
}

auto WindowsProcessManager::terminateByHandle(core::platform::ProcessId pid)
    -> std::expected<void, core::platform::PlatformError>
{
    auto const process = handleOf(pid);
    if (!process || TerminateProcess(process.get(), 1) == 0)
        return std::unexpected(core::platform::PlatformError::SignalFailed);
    return {};
}

std::expected<void, core::platform::PlatformError> WindowsProcessManager::terminateGroup(
    core::platform::ProcessId group)
{
    auto job = std::shared_ptr<void> {};
    auto members = std::vector<ProcessHandle> {};
    {
        auto const lock = std::scoped_lock { _mutex };
        auto const found = _groups.find(group);
        if (found == _groups.end())
            return std::unexpected(core::platform::PlatformError::SignalFailed);
        job = found->second.job;
        for (auto const member: found->second.members)
            if (auto const process = _processHandles.find(member); process != _processHandles.end())
                members.push_back(process->second);
    }

    auto hasEnded = job && TerminateJobObject(job.get(), 1) != 0;
    // Those that could not be assigned to the job. It fails for all that have ended.
    for (auto const& member: members)
        if (TerminateProcess(member.get(), 1) != 0)
            hasEnded = true;
    if (!hasEnded)
        return std::unexpected(core::platform::PlatformError::SignalFailed);
    return {};
}

std::expected<core::platform::ProcessId, core::platform::PlatformError> WindowsProcessManager::
    getForegroundPgrp(core::platform::NativeHandle /*fd*/)
{
    return static_cast<core::platform::ProcessId>(GetCurrentProcessId());
}

std::expected<void, core::platform::PlatformError> WindowsProcessManager::setForegroundPgrp(
    core::platform::NativeHandle /*fd*/, core::platform::ProcessId /*pgid*/)
{
    return {};
}

std::expected<core::platform::NativeHandle, core::platform::PlatformError> WindowsProcessManager::openFile(
    std::filesystem::path const& path, int flags, int /*mode*/)
{
    DWORD access = 0;
    DWORD creation = OPEN_EXISTING;

    // O_RDONLY is 0, so it cannot be asked for like the others.
    auto const isWriteOnly = (flags & (O_WRONLY | O_RDWR)) == O_WRONLY;
    if (!isWriteOnly)
        access |= GENERIC_READ;
    // Without the right to write anywhere else, every write goes to the end of the file, also after another
    // process has written there.
    constexpr auto AppendOnly = DWORD { FILE_READ_ATTRIBUTES | (FILE_GENERIC_WRITE & ~FILE_WRITE_DATA) };
    auto const isAppending = (flags & O_APPEND) != 0;
    if ((flags & O_WRONLY) == O_WRONLY || (flags & O_RDWR) == O_RDWR)
        access |= isAppending ? AppendOnly : DWORD { GENERIC_WRITE };

    if (flags & O_CREAT)
    {
        if (flags & O_TRUNC)
            creation = CREATE_ALWAYS;
        else
            creation = OPEN_ALWAYS;
    }
    else if (flags & O_TRUNC)
    {
        creation = TRUNCATE_EXISTING;
    }

    SECURITY_ATTRIBUTES sa {};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    sa.lpSecurityDescriptor = nullptr;

    // Special-case the POSIX /dev/null alias; pass any other path through unchanged
    // to preserve the original wide-string form (round-tripping through generic_string()
    // can lose non-ASCII characters for arbitrary Windows paths).
    auto const widePath = path.wstring();
    auto const* pathToOpen = (widePath == L"/dev/null") ? L"NUL" : widePath.c_str();
    auto const open = [&](DWORD rights, DWORD how) {
        return CreateFileW(
            pathToOpen, rights, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, how, FILE_ATTRIBUTE_NORMAL, nullptr);
    };
    if (isAppending && creation == TRUNCATE_EXISTING)
    {
        // Windows truncates an existing file only for somebody who may write anywhere.
        auto const truncated = open(GENERIC_WRITE, TRUNCATE_EXISTING);
        if (truncated == INVALID_HANDLE_VALUE)
            return std::unexpected(openErrorOf(GetLastError()));
        CloseHandle(truncated);
        creation = OPEN_EXISTING;
    }
    auto const handle = open(access, creation);
    if (handle == INVALID_HANDLE_VALUE)
        return std::unexpected(openErrorOf(GetLastError()));

    return handle;
}

std::expected<core::platform::ProcessId, core::platform::PlatformError> WindowsProcessManager::createSession()
{
    return static_cast<core::platform::ProcessId>(GetCurrentProcessId());
}

std::expected<void, core::platform::PlatformError> WindowsProcessManager::setProcessGroup(
    core::platform::ProcessId pid, core::platform::ProcessId pgid)
{
    auto const lock = std::scoped_lock { _mutex };
    _groups[pgid == 0 ? pid : pgid].members.push_back(pid);
    return {};
}

std::expected<void, core::platform::PlatformError> WindowsProcessManager::duplicateFd(
    core::platform::NativeHandle src, core::platform::NativeHandle dst)
{
    auto const targetHandle = [](core::platform::NativeHandle h) -> DWORD {
        auto const hStdin = GetStdHandle(STD_INPUT_HANDLE);
        auto const hStdout = GetStdHandle(STD_OUTPUT_HANDLE);
        auto const hStderr = GetStdHandle(STD_ERROR_HANDLE);
        if (h == hStdin)
            return STD_INPUT_HANDLE;
        if (h == hStdout)
            return STD_OUTPUT_HANDLE;
        if (h == hStderr)
            return STD_ERROR_HANDLE;
        return static_cast<DWORD>(-1);
    };

    auto const stdHandleType = targetHandle(dst);
    if (stdHandleType != static_cast<DWORD>(-1))
    {
        if (!SetStdHandle(stdHandleType, src))
            return std::unexpected(core::platform::PlatformError::HandleDuplicationFailed);
        return {};
    }

    HANDLE dupHandle = INVALID_HANDLE_VALUE;
    if (!DuplicateHandle(
            GetCurrentProcess(), src, GetCurrentProcess(), &dupHandle, 0, TRUE, DUPLICATE_SAME_ACCESS))
    {
        return std::unexpected(core::platform::PlatformError::HandleDuplicationFailed);
    }

    return {};
}

void WindowsProcessManager::closeHandle(core::platform::NativeHandle handle) noexcept
{
    if (handle != core::platform::InvalidHandle)
        CloseHandle(handle);
}

void WindowsProcessManager::closeExtraHandles() noexcept
{
    // Windows handles are not inherited by default unless explicitly set
}

auto WindowsProcessManager::suspendProcess(core::platform::ProcessId pid)
    -> std::expected<void, core::platform::PlatformError>
{
    auto const snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE)
        return std::unexpected(core::platform::PlatformError::SignalFailed);

    THREADENTRY32 te {};
    te.dwSize = sizeof(te);

    if (Thread32First(snapshot, &te))
    {
        do
        {
            if (te.th32OwnerProcessID == pid)
            {
                auto const hThread = OpenThread(THREAD_SUSPEND_RESUME, FALSE, te.th32ThreadID);
                if (hThread != nullptr)
                {
                    SuspendThread(hThread);
                    CloseHandle(hThread);
                }
            }
        } while (Thread32Next(snapshot, &te));
    }

    CloseHandle(snapshot);
    return {};
}

auto WindowsProcessManager::resumeProcess(core::platform::ProcessId pid)
    -> std::expected<void, core::platform::PlatformError>
{
    auto const snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE)
        return std::unexpected(core::platform::PlatformError::SignalFailed);

    THREADENTRY32 te {};
    te.dwSize = sizeof(te);

    if (Thread32First(snapshot, &te))
    {
        do
        {
            if (te.th32OwnerProcessID == pid)
            {
                auto const hThread = OpenThread(THREAD_SUSPEND_RESUME, FALSE, te.th32ThreadID);
                if (hThread != nullptr)
                {
                    ResumeThread(hThread);
                    CloseHandle(hThread);
                }
            }
        } while (Thread32Next(snapshot, &te));
    }

    CloseHandle(snapshot);
    return {};
}

} // namespace endo::platform

#endif // _WIN32
