// SPDX-License-Identifier: Apache-2.0
#include <core/WideString.hpp>

#include <array>
#include <utility>

#include <runtime/natives/System.hpp>

#ifndef NOMINMAX
    #define NOMINMAX
#endif
#include <windows.h>

namespace endo::runtime::natives
{

namespace
{
    /// What Windows itself has in `PATHEXT` for programs.
    constexpr auto ProgramEndings = std::array<std::string_view, 4> { ".com", ".exe", ".bat", ".cmd" };

    /// The highest number of a signal.
    constexpr auto LastSignal = int64_t { 31 };

    /// Files on Windows can always be read and executed, as far as these permissions can tell.
    constexpr auto ReadAndExecute = int64_t { 0555 };
    constexpr auto Write = int64_t { 0222 };

    std::string temporaryDirectory()
    {
        // The system returns at most this many characters, and one for the end.
        auto buffer = std::array<wchar_t, MAX_PATH + 2> {};
        auto const size = GetTempPathW(static_cast<DWORD>(buffer.size()), buffer.data());
        return core::toUtf8(std::wstring_view { buffer.data(), size < buffer.size() ? size : 0 });
    }

    /// A time of Windows, which counts 100 nanoseconds from the start of 1601, in seconds since 1970.
    int64_t toEpoch(FILETIME time)
    {
        constexpr auto TicksPerSecond = uint64_t { 10'000'000 };
        constexpr auto SecondsFrom1601To1970 = int64_t { 11'644'473'600 };
        auto const ticks = (uint64_t { time.dwHighDateTime } << 32U) | time.dwLowDateTime;
        return static_cast<int64_t>(ticks / TicksPerSecond) - SecondsFrom1601To1970;
    }

    /// What Windows knows about an entry. Does not follow links.
    std::expected<WIN32_FILE_ATTRIBUTE_DATA, std::error_code> attributesOf(std::filesystem::path const& path)
    {
        auto const lastError = [] {
            return std::error_code { static_cast<int>(GetLastError()), std::system_category() };
        };
        auto data = WIN32_FILE_ATTRIBUTE_DATA {};
        if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data) != 0)
            return data;
        if (GetLastError() != ERROR_SHARING_VIOLATION)
            return std::unexpected(lastError());

        // A file that the system keeps to itself, such as pagefile.sys. Its directory knows as much.
        auto entry = WIN32_FIND_DATAW {};
        auto* const search = FindFirstFileW(path.c_str(), &entry);
        if (search == INVALID_HANDLE_VALUE)
            return std::unexpected(lastError());
        FindClose(search);
        return WIN32_FILE_ATTRIBUTE_DATA {
            .dwFileAttributes = entry.dwFileAttributes,
            .ftCreationTime = entry.ftCreationTime,
            .ftLastAccessTime = entry.ftLastAccessTime,
            .ftLastWriteTime = entry.ftLastWriteTime,
            .nFileSizeHigh = entry.nFileSizeHigh,
            .nFileSizeLow = entry.nFileSizeLow,
        };
    }

    class WindowsEntryReader final: public EntryReader
    {
      public:
        [[nodiscard]] std::expected<EntryStatus, std::error_code> read(
            std::filesystem::path const& path) const override
        {
            auto const found = attributesOf(path);
            if (!found)
                return std::unexpected(found.error());
            auto const& data = *found;
            auto ignored = std::error_code {};
            auto const isSymlink =
                std::filesystem::is_symlink(std::filesystem::symlink_status(path, ignored));
            auto const isReadOnly = (data.dwFileAttributes & FILE_ATTRIBUTE_READONLY) != 0;
            auto const isDirectory = (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            auto const size = (uint64_t { data.nFileSizeHigh } << 32U) | data.nFileSizeLow;
            return EntryStatus {
                .size = static_cast<int64_t>(size),
                .mode = isReadOnly ? ReadAndExecute : ReadAndExecute | Write,
                .mtime = toEpoch(data.ftLastWriteTime),
                .isDir = isDirectory && !isSymlink,
                .isSymlink = isSymlink,
                .target = isSymlink ? std::filesystem::read_symlink(path, ignored) : std::filesystem::path {},
            };
        }
    };

    /// Closes a handle of the system.
    struct HandleCloser
    {
        /// @param handle What to close.
        void operator()(HANDLE handle) const noexcept { CloseHandle(handle); }
    };

    class WindowsProcessControl final: public ProcessControl
    {
      public:
        [[nodiscard]] int64_t ownProcess() const override { return int64_t { GetCurrentProcessId() }; }

        [[nodiscard]] std::expected<void, std::string> send(int64_t process, int64_t signal) override
        {
            if (!std::in_range<DWORD>(process))
                return std::unexpected("there is no such process");
            if (signal < 0 || signal > LastSignal)
                return std::unexpected("there is no such signal");
            auto access = DWORD { PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE };
            if (signal != 0)
                access |= DWORD { PROCESS_TERMINATE };
            auto const handle = std::unique_ptr<void, HandleCloser> { OpenProcess(
                access, FALSE, static_cast<DWORD>(process)) };
            if (!handle)
                return std::unexpected(core::systemErrorMessage(GetLastError()));
            // The system ignores the lowest two bits of a number, and keeps a process that has ended as long
            // as somebody has it open.
            if (GetProcessId(handle.get()) != static_cast<DWORD>(process)
                || WaitForSingleObject(handle.get(), 0) != WAIT_TIMEOUT)
                return std::unexpected("there is no such process");
            if (signal != 0 && TerminateProcess(handle.get(), static_cast<UINT>(128 + signal)) == 0)
                return std::unexpected(core::systemErrorMessage(GetLastError()));
            return {};
        }
    };
} // namespace

SystemConventions nativeSystemConventions()
{
    return { .pathStyle = PathStyle::Windows,
             .programEndings = ProgramEndings,
             .temporaryDirectory = temporaryDirectory };
}

std::unique_ptr<EntryReader> nativeEntryReader()
{
    return std::make_unique<WindowsEntryReader>();
}

std::unique_ptr<ProcessControl> nativeProcessControl()
{
    return std::make_unique<WindowsProcessControl>();
}

} // namespace endo::runtime::natives
