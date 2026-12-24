// SPDX-License-Identifier: Apache-2.0
#if defined(__APPLE__)

    #include <core/testing/ScopedTempDir.hpp>

    #include <catch2/catch_test_macros.hpp>

    #include <algorithm>
    #include <array>
    #include <cerrno>
    #include <csignal>
    #include <cstddef>
    #include <cstdint>
    #include <filesystem>
    #include <optional>
    #include <ranges>
    #include <set>
    #include <span>
    #include <string>
    #include <vector>

    #include <sys/sysctl.h>
    #include <sys/wait.h>

    #include <libproc.h>
    #include <pwd.h>
    #include <spawn.h>
    #include <unistd.h>

    #include "darwin/DarwinProcessProvider.hpp"

using namespace endo::platform;

TEST_CASE("DarwinProcessProvider.lists_current_process", "[platform][darwin]")
{
    DarwinProcessProvider provider;
    auto const processes = provider.listProcesses();

    auto const myPid = static_cast<int64_t>(getpid());
    auto const it = std::ranges::find(processes, myPid, &ProcessEntry::pid);
    REQUIRE(it != processes.end());
    CHECK(it->ppid > 0);
    CHECK(!it->user.empty());
    CHECK(!it->command.empty());
    CHECK(it->memKb > 0);
}

TEST_CASE("DarwinProcessProvider.lists_init_process", "[platform][darwin]")
{
    DarwinProcessProvider provider;
    auto const processes = provider.listProcesses();

    // PID 1 (launchd) should always exist on macOS
    auto const it = std::ranges::find(processes, int64_t { 1 }, &ProcessEntry::pid);
    REQUIRE(it != processes.end());
    CHECK(it->ppid == 0);
    CHECK(it->command == "launchd");
}

TEST_CASE("DarwinProcessProvider.sorted_by_pid", "[platform][darwin]")
{
    DarwinProcessProvider provider;
    auto const processes = provider.listProcesses();
    REQUIRE(!processes.empty());
    CHECK(std::ranges::is_sorted(processes, {}, &ProcessEntry::pid));
}

TEST_CASE("DarwinProcessProvider.fields_are_reasonable", "[platform][darwin]")
{
    DarwinProcessProvider provider;
    auto const processes = provider.listProcesses();
    REQUIRE(!processes.empty());
    for (auto const& p: processes)
    {
        CHECK(p.pid > 0);
        CHECK(p.cpuPercent >= 0.0);
        CHECK(p.memKb >= 0);
    }
}

namespace
{

/// A system of which the test says what runs.
struct FakeSystem
{
    std::vector<pid_t> running;   ///< What the system lists.
    std::set<pid_t> ended;        ///< Listed, but gone when asked about.
    std::set<pid_t> refusing;     ///< Listed, but the system does not tell about them.
    std::vector<pid_t> described; ///< What was asked about.
    std::size_t growths = 0;      ///< So often, more start after the number was told than there is room for.
    int reads = 0;                ///< How often the list was read.

    [[nodiscard]] DarwinProcessProvider::SystemCalls calls()
    {
        return {
            .list =
                [this](std::span<pid_t> table) {
                    if (table.empty())
                        return static_cast<int>(running.size());
                    ++reads;
                    if (growths > 0)
                    {
                        --growths;
                        for (auto next = running.back() + 1; running.size() <= table.size(); ++next)
                            running.push_back(next);
                    }
                    auto const count = std::min(table.size(), running.size());
                    std::ranges::copy_n(running.begin(), static_cast<std::ptrdiff_t>(count), table.begin());
                    return static_cast<int>(count);
                },
            .describe =
                [this](pid_t pid, proc_bsdshortinfo& info) {
                    described.push_back(pid);
                    if (ended.contains(pid))
                        return ESRCH;
                    if (refusing.contains(pid))
                        return EPERM;
                    info = {};
                    info.pbsi_ppid = 1;
                    info.pbsi_uid = 0;
                    // As long as the field, so that nothing ends it.
                    std::ranges::fill(info.pbsi_comm, 'n');
                    return 0;
                },
            .measure = [](pid_t /*pid*/, proc_taskinfo& /*info*/) { return EPERM; },
        };
    }
};

/// What the system says about one process by the way of `sysctl`.
struct Told
{
    std::int64_t ppid = 0;
    uid_t uid = 0;
    std::string command;
};

[[nodiscard]] std::optional<Told> toldBySysctl(pid_t pid)
{
    auto mib = std::array { CTL_KERN, KERN_PROC, KERN_PROC_PID, static_cast<int>(pid) };
    auto process = kinfo_proc {};
    auto size = sizeof(process);
    if (sysctl(mib.data(), mib.size(), &process, &size, nullptr, 0) != 0 || size == 0)
        return std::nullopt;
    return Told { .ppid = process.kp_eproc.e_ppid,
                  .uid = process.kp_eproc.e_ucred.cr_uid,
                  .command = process.kp_proc.p_comm };
}

/// A process of the test's own, under a name that is longer than the system keeps.
class Child
{
  public:
    explicit Child(std::filesystem::path const& program)
    {
        auto name = program.string();
        auto seconds = std::string { "60" };
        auto arguments = std::array<char*, 3> { name.data(), seconds.data(), nullptr };
        auto environment = std::array<char*, 1> { nullptr };
        REQUIRE(posix_spawn(&_pid, name.c_str(), nullptr, nullptr, arguments.data(), environment.data())
                == 0);
    }

    Child(Child const&) = delete;
    Child(Child&&) = delete;
    Child& operator=(Child const&) = delete;
    Child& operator=(Child&&) = delete;

    ~Child()
    {
        kill(_pid, SIGKILL);
        waitpid(_pid, nullptr, 0);
    }

    [[nodiscard]] pid_t pid() const noexcept { return _pid; }

  private:
    pid_t _pid = 0;
};

} // namespace

TEST_CASE("DarwinProcessProvider.processes_start_in_between", "[platform][darwin]")
{
    auto system = FakeSystem {};
    system.running = { 1, 2, 3 };
    auto const provider = DarwinProcessProvider { system.calls() };
    CHECK(provider.listProcesses().size() == 3);
    CHECK(system.reads == 1);

    // More than there is room for, twice.
    system.growths = 2;
    system.reads = 0;
    auto const processes = provider.listProcesses();
    CHECK(system.reads == 3);
    CHECK(processes.size() == system.running.size());

    // It does not try for ever, and then shows what fitted.
    system.growths = 1'000;
    system.reads = 0;
    CHECK(!provider.listProcesses().empty());
    CHECK(system.reads == 4);
}

TEST_CASE("DarwinProcessProvider.ended_and_refusing_processes", "[platform][darwin]")
{
    auto system = FakeSystem {};
    // The system's own process, 0, is no process to show.
    system.running = { 4, 0, 3, 2 };
    system.ended = { 3 };
    system.refusing = { 4 };
    auto const processes = DarwinProcessProvider { system.calls() }.listProcesses();
    REQUIRE(processes.size() == 2);

    CHECK(processes[0].pid == 2);
    CHECK(processes[0].ppid == 1);
    CHECK(processes[0].user == "root");
    CHECK(processes[0].command == std::string(MAXCOMLEN, 'n'));
    CHECK(processes[0].memKb == 0);

    // Of one that refuses, its number is all that is known.
    CHECK(processes[1].pid == 4);
    CHECK(processes[1].ppid == 0);
    CHECK(processes[1].user.empty());
    CHECK(processes[1].command.empty());
}

TEST_CASE("DarwinProcessProvider.stops_between_two_processes", "[platform][darwin]")
{
    auto system = FakeSystem {};
    system.running = { 1, 2, 3, 4, 5 };
    auto const provider = DarwinProcessProvider { system.calls() };
    CHECK(!provider.listUnlessStopped([&] { return system.described.size() == 2; }).has_value());
    CHECK(system.described.size() == 2);

    auto const whole = provider.listUnlessStopped([] { return false; });
    REQUIRE(whole.has_value());
    CHECK(whole->size() == 5);
}

TEST_CASE("DarwinProcessProvider.tells_what_sysctl_told", "[platform][darwin]")
{
    auto const directory = core::testing::ScopedTempDir { "endo_ps" };
    auto const program = directory / "a-rather-long-program-name";
    std::filesystem::copy_file("/bin/sleep", program);
    auto const child = Child { program };

    auto const processes = DarwinProcessProvider {}.listProcesses();
    for (auto const pid: { getpid(), child.pid(), pid_t { 1 } })
    {
        CAPTURE(pid);
        auto const told = toldBySysctl(pid);
        REQUIRE(told);
        auto const it = std::ranges::find(processes, static_cast<std::int64_t>(pid), &ProcessEntry::pid);
        REQUIRE(it != processes.end());
        CHECK(it->ppid == told->ppid);
        CHECK(it->command == told->command);
        auto const* const owner = getpwuid(told->uid);
        REQUIRE(owner != nullptr);
        CHECK(it->user == owner->pw_name);
    }
}

TEST_CASE("DarwinProcessProvider.lists_an_ended_child_that_is_not_waited_for", "[platform][darwin]")
{
    auto const directory = core::testing::ScopedTempDir { "endo_ps" };
    auto const child = Child { "/usr/bin/true" };
    auto ended = siginfo_t {};
    REQUIRE(waitid(P_PID, static_cast<id_t>(child.pid()), &ended, WEXITED | WNOWAIT) == 0);

    // As `ps` shows it.
    auto const processes = DarwinProcessProvider {}.listProcesses();
    CHECK(std::ranges::contains(processes, static_cast<std::int64_t>(child.pid()), &ProcessEntry::pid));
}

#endif // __APPLE__
