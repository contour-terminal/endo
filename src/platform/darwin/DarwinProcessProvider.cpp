// SPDX-License-Identifier: Apache-2.0
#include "DarwinProcessProvider.hpp"

#if defined(__APPLE__)

    #include <algorithm>
    #include <array>
    #include <cerrno>
    #include <ctime>
    #include <span>
    #include <string>
    #include <utility>
    #include <vector>

    #include <sys/sysctl.h>

    #include <libproc.h>
    #include <pwd.h>
    #include <unistd.h>

namespace endo::platform
{

namespace
{
    std::string uidToUsername(uid_t uid)
    {
        struct passwd pwd {};
        struct passwd* result = nullptr;
        std::array<char, 1024> buf {};
        if (getpwuid_r(uid, &pwd, buf.data(), buf.size(), &result) == 0 && result)
            return result->pw_name;
        return std::to_string(uid);
    }

    double getSystemUptimeSeconds()
    {
        struct timeval boottime {};
        size_t size = sizeof(boottime);
        int mib[2] = { CTL_KERN, KERN_BOOTTIME };
        if (sysctl(mib, 2, &boottime, &size, nullptr, 0) == 0)
            return static_cast<double>(std::time(nullptr) - boottime.tv_sec);
        return 0.0;
    }

    /// @param size The number of bytes that a structure takes.
    /// @param written What proc_pidinfo() returned.
    /// @return 0, or the number of the error.
    [[nodiscard]] int errorOf(int written, std::size_t size) noexcept
    {
        if (static_cast<std::size_t>(written) == size)
            return 0;
        return errno != 0 ? errno : EIO;
    }

    /// Asks this system, see DarwinProcessProvider::SystemCalls.
    [[nodiscard]] DarwinProcessProvider::SystemCalls thisSystem()
    {
        return {
            .list =
                [](std::span<pid_t> table) {
                    return proc_listallpids(table.empty() ? nullptr : table.data(),
                                            static_cast<int>(table.size_bytes()));
                },
            .describe =
                [](pid_t pid, proc_bsdshortinfo& info) {
                    errno = 0;
                    // The 1 also asks for a process that has ended and is not waited for.
                    return errorOf(proc_pidinfo(pid, PROC_PIDT_SHORTBSDINFO, 1, &info, sizeof(info)),
                                   sizeof(info));
                },
            .measure =
                [](pid_t pid, proc_taskinfo& info) {
                    errno = 0;
                    return errorOf(proc_pidinfo(pid, PROC_PIDTASKINFO, 0, &info, sizeof(info)), sizeof(info));
                },
        };
    }

    /// @return The numbers of all processes; none only if the system does not tell.
    [[nodiscard]] std::vector<pid_t> allProcesses(DarwinProcessProvider::SystemCalls const& calls)
    {
        // New processes can start between asking for the number and reading, and then not all of them fit,
        // of which the system says nothing. So there is room for more, and for even more each time that the
        // table was filled. What fitted the last time is better than nothing.
        auto result = std::vector<pid_t> {};
        for (auto const room: { size_t { 64 }, size_t { 1'024 }, size_t { 16'384 }, size_t { 262'144 } })
        {
            auto const expected = calls.list({});
            if (expected <= 0)
                return {};
            result.assign(static_cast<size_t>(expected) + room, 0);
            auto const count = calls.list(result);
            if (count <= 0)
                return {};
            auto const isFull = static_cast<size_t>(count) >= result.size();
            result.resize(std::min(static_cast<size_t>(count), result.size()));
            if (!isFull)
                break;
        }
        return result;
    }
} // namespace

DarwinProcessProvider::DarwinProcessProvider(): DarwinProcessProvider { thisSystem() }
{
}

DarwinProcessProvider::DarwinProcessProvider(SystemCalls calls): _calls { std::move(calls) }
{
}

std::vector<ProcessEntry> DarwinProcessProvider::listProcesses() const
{
    return listUnlessStopped({}).value_or(std::vector<ProcessEntry> {});
}

std::optional<std::vector<ProcessEntry>> DarwinProcessProvider::listUnlessStopped(
    std::function<bool()> const& isStopped) const
{
    auto const processes = allProcesses(_calls);
    auto const uptimeSeconds = getSystemUptimeSeconds();

    std::vector<ProcessEntry> entries;
    entries.reserve(processes.size());

    for (auto const pid: processes)
    {
        if (pid <= 0)
            continue;
        if (isStopped && isStopped())
            return std::nullopt;

        ProcessEntry entry {};
        entry.pid = pid;

        auto about = proc_bsdshortinfo {};
        auto const error = _calls.describe(pid, about);
        // It has ended since the list was made.
        if (error == ESRCH)
            continue;
        if (error == 0)
        {
            entry.ppid = about.pbsi_ppid;
            entry.user = uidToUsername(about.pbsi_uid);
            auto const name = std::span { about.pbsi_comm };
            entry.command.assign(name.begin(), std::ranges::find(name, '\0'));
        }

        auto taskInfo = proc_taskinfo {};
        if (_calls.measure(pid, taskInfo) == 0)
        {
            entry.memKb = static_cast<int64_t>(taskInfo.pti_resident_size / 1024);

            if (uptimeSeconds > 0.0)
            {
                auto const totalCpuNs =
                    static_cast<double>(taskInfo.pti_total_user + taskInfo.pti_total_system);
                entry.cpuPercent = (totalCpuNs / (uptimeSeconds * 1e9)) * 100.0;
            }
        }

        entries.push_back(std::move(entry));
    }

    std::ranges::sort(entries, {}, &ProcessEntry::pid);
    return entries;
}

} // namespace endo::platform

#endif // __APPLE__
