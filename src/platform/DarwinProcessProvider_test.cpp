// SPDX-License-Identifier: Apache-2.0
#if defined(__APPLE__)

    #include <catch2/catch_test_macros.hpp>

    #include <algorithm>
    #include <cerrno>
    #include <cstddef>
    #include <ranges>
    #include <span>

    #include <sys/sysctl.h>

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

TEST_CASE("DarwinProcessProvider.processes_start_in_between", "[platform][darwin]")
{
    // Each time after the size was told, so many processes start that they do not fit.
    auto running = std::size_t { 10 };
    auto growths = 0;
    auto reads = 0;
    auto const provider = DarwinProcessProvider { [&](void* table, std::size_t* size) {
        if (table != nullptr)
        {
            ++reads;
            if (growths > 0)
            {
                --growths;
                running = (*size / sizeof(kinfo_proc)) + 1;
            }
            if (*size < running * sizeof(kinfo_proc))
                return ENOMEM;
            for (auto number = 0; auto& process: std::span { static_cast<kinfo_proc*>(table), running })
                process.kp_proc.p_pid = ++number;
        }
        *size = running * sizeof(kinfo_proc);
        return 0;
    } };
    CHECK(provider.listProcesses().size() == 10);
    CHECK(reads == 1);

    growths = 2;
    reads = 0;
    auto const processes = provider.listProcesses();
    CHECK(reads == 3);
    CHECK(processes.size() == running);

    // It does not try for ever.
    growths = 1'000;
    reads = 0;
    CHECK(provider.listProcesses().empty());
    CHECK(reads == 4);
}

#endif // __APPLE__
