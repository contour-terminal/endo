// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <csignal>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#include <commands/TestServices.hpp>
#include <platform/PosixCompat.hpp>

using namespace endo::commands;
using namespace endo::commands::testing;
using core::platform::ProcessId;
using endo::platform::WaitResult;

namespace
{

using Signals = std::vector<std::pair<ProcessId, int>>;

/// What sendSignal() takes for a group.
ProcessId group(int leader)
{
    return static_cast<ProcessId>(-leader);
}

/// Lets `timeout` find the program `/bin/tool`.
void addTool(Services& services)
{
    REQUIRE(services.files.writeFile("/bin/tool", "").has_value());
    REQUIRE(services.files.setPermissions("/bin/tool", std::filesystem::perms::all).has_value());
}

} // namespace

TEST_CASE("kill asks the shell for jobs", "[commands]")
{
    auto services = Services {};
    CHECK(runWith(services, { "kill", "%1" })
          == Outcome { .exitCode = 1, .errors = "kill: %1: no such job\n" });

    auto const hooks = ShellHooks { .jobGroup = [](int job) {
        return job == 1 ? std::optional<ProcessId> { 50 } : std::nullopt;
    } };
    services.shell = &hooks;
    CHECK(runWith(services, { "kill", "-9", "%1", "%2", "60" })
          == Outcome { .exitCode = 1, .errors = "kill: %2: no such job\n" });
    CHECK(services.processes.sentSignals() == Signals { { group(50), 9 }, { 60, 9 } });
}

TEST_CASE("pkill spares its own process", "[commands]")
{
    auto services = Services {};
    services.processList.setProcesses({
        { .pid = 7, .ppid = 1, .user = "user", .cpuPercent = 0, .memKb = 0, .command = "endo" },
        { .pid = 8, .ppid = 1, .user = "user", .cpuPercent = 0, .memKb = 0, .command = "endo" },
    });
    CHECK(runWith(services, { "pkill", "endo" }) == Outcome {});
    CHECK(services.processes.sentSignals() == Signals { { 8, 15 } });
    CHECK(runWith(services, { "pgrep", "-d", ",", "endo" }) == Outcome { .output = "7,8\n" });
}

TEST_CASE("Ctrl-C ends the commands that list processes", "[commands]")
{
    auto services = Services {};
    services.processList.setProcesses(
        { { .pid = 8, .ppid = 1, .user = "user", .cpuPercent = 0, .memKb = 0, .command = "endo" } });
    services.stop = [] {
        return true;
    };
    for (auto const* const command: { "pkill", "pgrep", "pidof" })
        CHECK(runWith(services, { command, "endo" }) == Outcome { .exitCode = 130 });
    CHECK(runWith(services, { "ps" }) == Outcome { .exitCode = 130 });
    CHECK(services.processes.sentSignals().empty());
}

TEST_CASE("timeout hands on its streams and variables", "[commands]")
{
    auto services = Services {};
    addTool(services);
    services.variables = { { "PATH", "/bin" }, { "A", "1" } };
    services.processes.onWait([](auto, auto) { return WaitResult { .exitCode = 3 }; });
    CHECK(services
              .run({ "timeout", "5", "/bin/tool", "x" },
                   core::platform::standardInput(),
                   core::platform::standardOutput(),
                   core::platform::standardError())
              .first
          == 3);

    REQUIRE(services.processes.spawnedConfigs().size() == 1);
    auto const& config = services.processes.spawnedConfigs().front();
    CHECK(config.program == "/bin/tool");
    CHECK(config.arguments == Arguments { "x" });
    CHECK(config.stdinFd == core::platform::standardInput());
    CHECK(config.stdoutFd == core::platform::standardOutput());
    CHECK(config.stderrFd == core::platform::standardError());
    CHECK(config.environmentOverlay == services.variables);
    CHECK(config.processGroup == ProcessId { 0 });

    CHECK(runWith(services, { "timeout", "5", "none" })
          == Outcome { .exitCode = 127, .errors = "timeout: none: command not found\n" });
}

TEST_CASE("timeout has endo run a WebAssembly file", "[commands]")
{
    auto services = Services {};
    addTool(services);
    REQUIRE(services.files.writeFile("/bin/tool", std::string_view { "\0asm\1\0\0\0", 8 }));
    services.processes.onWait([](auto, auto) { return WaitResult { .exitCode = 3 }; });
    CHECK(runWith(services, { "timeout", "5", "/bin/tool", "x" }).exitCode == 3);
    REQUIRE(services.processes.spawnedConfigs().size() == 1);
    CHECK(services.processes.spawnedConfigs().front().program == "/bin/endo");
    // With the separators of the system.
    auto const file = std::filesystem::path { "/bin/tool" }.make_preferred().string();
    CHECK(services.processes.spawnedConfigs().front().arguments
          == Arguments { "wasm", "run", "--", file, "x" });
}

TEST_CASE("timeout ends its program", "[commands]")
{
    auto services = Services {};
    addTool(services);
    // The program ends once it gets a signal that it does not ignore.
    auto ignored = 0;
    services.processes.onWait([&](auto, auto) {
        auto const& sent = services.processes.sentSignals();
        for (auto const& [process, signal]: sent)
            if (signal != ignored && signal != SIGCONT)
                return WaitResult { .signaled = true, .signal = signal };
        return WaitResult { .running = true };
    });

    SECTION("at the end of the time")
    {
        CHECK(runWith(services, { "timeout", "0.02", "/bin/tool" }) == Outcome { .exitCode = 124 });
        CHECK(services.processes.sentSignals() == Signals { { 1000, SIGTERM }, { 1000, SIGCONT } });
    }

    SECTION("by force if it has to")
    {
        ignored = SIGTERM;
        CHECK(runWith(services, { "timeout", "-v", "--preserve-status", "-k", "0.02", "0.02", "/bin/tool" })
              == Outcome { .exitCode = 137,
                           .errors = "timeout: sending signal 15 to command '/bin/tool'\n"
                                     "timeout: sending SIGKILL to command '/bin/tool'\n" });
        CHECK(services.processes.sentSignals()
              == Signals { { 1000, SIGTERM }, { 1000, SIGCONT }, { 1000, SIGKILL } });
    }

    SECTION("with Ctrl-C, also without a limit")
    {
        services.stop = [] {
            return true;
        };
        CHECK(runWith(services, { "timeout", "0", "/bin/tool" }) == Outcome { .exitCode = 130 });
        CHECK(services.processes.sentSignals()
              == Signals { { group(1000), SIGINT }, { group(1000), SIGCONT } });
    }

    SECTION("by force with the second Ctrl-C where a program may not notice the first")
    {
        ignored = SIGINT;
        services.processes.setForcingInterrupt(2);
        // As the shell answers: yes once for each press.
        auto asked = 0;
        services.stop = [&asked] {
            ++asked;
            return asked == 1 || asked == 3;
        };
        CHECK(runWith(services, { "timeout", "0", "/bin/tool" }) == Outcome { .exitCode = 130 });
        CHECK(services.processes.sentSignals()
              == Signals { { group(1000), SIGINT }, { group(1000), SIGCONT }, { 1000, SIGKILL } });
    }
}
