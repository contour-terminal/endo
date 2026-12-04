// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <mutex>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

#include <platform/EnvironmentBlock.hpp>
#include <platform/PosixCompat.hpp>
#include <platform/Process.hpp>
#include <platform/windows/CommandLine.hpp>
#include <platform/windows/HandleInheritance.hpp>

#if defined(_WIN32)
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

    [[nodiscard]] std::wstring utf8ToWide(std::string_view s)
    {
        if (s.empty())
            return {};
        auto const size = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
        auto out = std::wstring(static_cast<size_t>(size), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), size);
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
} // namespace

WindowsProcessManager& WindowsProcessManager::instance()
{
    static WindowsProcessManager pm;
    return pm;
}

std::expected<core::platform::ProcessId, core::platform::PlatformError> WindowsProcessManager::spawn(
    SpawnConfig const& config)
{
    auto cmdLine = buildCommandLine(config.program.string(), config.arguments);

    STARTUPINFOW si {};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;

    auto const mapHandle = [](core::platform::NativeHandle fd, DWORD stdType) -> HANDLE {
        if (fd == INVALID_HANDLE_VALUE)
            return GetStdHandle(stdType);
        return fd;
    };

    si.hStdInput = mapHandle(config.stdinFd, STD_INPUT_HANDLE);
    si.hStdOutput = mapHandle(config.stdoutFd, STD_OUTPUT_HANDLE);
    si.hStdError = mapHandle(config.stderrFd, STD_ERROR_HANDLE);

    DWORD flags = CREATE_UNICODE_ENVIRONMENT;
    if (config.newConsoleProcessGroup)
        flags |= CREATE_NEW_PROCESS_GROUP;

    auto envBlock = std::wstring {};
    if (!config.environmentOverlay.empty())
        envBlock = buildEnvironmentBlock(config.environmentOverlay);
    void* const envPtr = envBlock.empty() ? nullptr : envBlock.data();

    PROCESS_INFORMATION pi {};
    // A child inheriting handles must not start while another one's are briefly inheritable.
    auto const err = [&]() -> DWORD {
        auto const lock = std::scoped_lock { handleInheritanceMutex() };
        if (CreateProcessW(nullptr, cmdLine.data(), nullptr, nullptr, TRUE, flags, envPtr, nullptr, &si, &pi)
            != 0)
            return ERROR_SUCCESS;
        return GetLastError();
    }();
    if (err != ERROR_SUCCESS)
    {
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND)
            return std::unexpected(core::platform::PlatformError::ProgramNotFound);
        return std::unexpected(core::platform::PlatformError::ExecFailed);
    }

    auto const pid = pi.dwProcessId;
    _processHandles[pid] = pi.hProcess;
    CloseHandle(pi.hThread);

    if (config.processGroup.has_value())
        _groupMembers[*config.processGroup].push_back(pid);

    return pid;
}

std::expected<WaitResult, core::platform::PlatformError> WindowsProcessManager::wait(
    core::platform::ProcessId pid, WaitFlags flags)
{
    auto const it = _processHandles.find(pid);
    if (it == _processHandles.end())
        return std::unexpected(core::platform::PlatformError::WaitFailed);

    auto const handle = it->second;
    auto const timeout = flags.test(WaitFlag::NoHang) ? 0 : INFINITE;

    auto const waitResult = WaitForSingleObject(handle, timeout);

    if (waitResult == WAIT_TIMEOUT)
        return WaitResult { .exitCode = -1, .signaled = false, .stopped = false, .signal = 0 };

    if (waitResult != WAIT_OBJECT_0)
        return std::unexpected(core::platform::PlatformError::WaitFailed);

    DWORD exitCode = 0;
    GetExitCodeProcess(handle, &exitCode);

    CloseHandle(handle);
    _processHandles.erase(it);

    return WaitResult {
        .exitCode = static_cast<int>(exitCode), .signaled = false, .stopped = false, .signal = 0
    };
}

std::expected<std::optional<std::pair<core::platform::ProcessId, WaitResult>>, core::platform::PlatformError>
WindowsProcessManager::waitPgid(core::platform::ProcessId pgid, WaitFlags flags)
{
    auto const groupIt = _groupMembers.find(pgid);
    if (groupIt == _groupMembers.end() || groupIt->second.empty())
        return std::nullopt;

    auto const& members = groupIt->second;
    std::vector<HANDLE> handles;
    std::vector<core::platform::ProcessId> pids;

    for (auto const memberPid: members)
    {
        if (auto const handleIt = _processHandles.find(memberPid); handleIt != _processHandles.end())
        {
            handles.push_back(handleIt->second);
            pids.push_back(memberPid);
        }
    }

    if (handles.empty())
        return std::nullopt;

    auto const timeout = flags.test(WaitFlag::NoHang) ? 0 : INFINITE;
    auto const waitResult =
        WaitForMultipleObjects(static_cast<DWORD>(handles.size()), handles.data(), FALSE, timeout);

    if (waitResult == WAIT_TIMEOUT)
        return std::nullopt;

    if (waitResult >= WAIT_OBJECT_0 && waitResult < WAIT_OBJECT_0 + handles.size())
    {
        auto const idx = waitResult - WAIT_OBJECT_0;
        auto const changedPid = pids[idx];

        DWORD exitCode = 0;
        GetExitCodeProcess(handles[idx], &exitCode);
        CloseHandle(handles[idx]);
        _processHandles.erase(changedPid);

        return std::pair { changedPid,
                           WaitResult { .exitCode = static_cast<int>(exitCode),
                                        .signaled = false,
                                        .stopped = false,
                                        .signal = 0 } };
    }

    return std::unexpected(core::platform::PlatformError::WaitFailed);
}

std::expected<void, core::platform::PlatformError> WindowsProcessManager::sendSignal(
    core::platform::ProcessId pid, int signal)
{
    if (signal == SIGINT)
    {
        // CTRL_C can only be delivered to a console process group. This succeeds for a
        // child created in its own group (CREATE_NEW_PROCESS_GROUP). A foreground child
        // that shares the shell's console group is not a group leader, so the event cannot
        // be targeted at it individually; fall back to terminating it by handle so callers
        // like `timeout --foreground -s INT` still stop the command.
        if (GenerateConsoleCtrlEvent(CTRL_C_EVENT, pid))
            return {};
        return terminateByHandle(pid);
    }

    if (signal == SIGTERM || signal == SIGKILL)
        return terminateByHandle(pid);

    if (signal == SIGTSTP)
        return suspendProcess(pid);

    if (signal == SIGCONT)
        return resumeProcess(pid);

    return {};
}

auto WindowsProcessManager::terminateByHandle(core::platform::ProcessId pid)
    -> std::expected<void, core::platform::PlatformError>
{
    auto const it = _processHandles.find(pid);
    if (it == _processHandles.end())
        return std::unexpected(core::platform::PlatformError::SignalFailed);

    if (!TerminateProcess(it->second, 1))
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

    if ((flags & O_RDONLY) == O_RDONLY || (flags & O_RDWR) == O_RDWR)
        access |= GENERIC_READ;
    if ((flags & O_WRONLY) == O_WRONLY || (flags & O_RDWR) == O_RDWR)
        access |= GENERIC_WRITE;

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
    auto const handle = CreateFileW(pathToOpen,
                                    access,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE,
                                    &sa,
                                    creation,
                                    FILE_ATTRIBUTE_NORMAL,
                                    nullptr);

    if (handle == INVALID_HANDLE_VALUE)
        return std::unexpected(core::platform::PlatformError::IoError);

    if (flags & O_APPEND)
        SetFilePointer(handle, 0, nullptr, FILE_END);

    return handle;
}

std::expected<core::platform::ProcessId, core::platform::PlatformError> WindowsProcessManager::createSession()
{
    return static_cast<core::platform::ProcessId>(GetCurrentProcessId());
}

std::expected<void, core::platform::PlatformError> WindowsProcessManager::setProcessGroup(
    core::platform::ProcessId pid, core::platform::ProcessId pgid)
{
    _groupMembers[pgid].push_back(pid);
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
