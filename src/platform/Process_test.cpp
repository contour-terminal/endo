// SPDX-License-Identifier: Apache-2.0
#include <core/platform/testing/MockFileInfoProvider.hpp>
#include <core/testing/ScopedTempDir.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <ranges>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include <platform/Pipe.hpp>
#include <platform/PosixCompat.hpp>
#include <platform/ProcessEnding.hpp>
#include <platform/Streams.hpp>
#include <platform/testing/MockProcessManager.hpp>
#include <platform/testing/MockProcessProvider.hpp>

#if !defined(_WIN32)
    #include <sys/resource.h>

    #include <fcntl.h>
    #include <unistd.h>
#endif

#if defined(_WIN32)
    #include <memory>

    #include <windows.h>
    // windows.h must precede tlhelp32.h.
    #include <tlhelp32.h>
#endif

using namespace endo::platform;

TEST_CASE("MockProcessManager.spawn_default", "[platform][mock]")
{
    testing::MockProcessManager pm;
    SpawnConfig config;
    config.program = "/bin/echo";
    config.arguments = { "hello" };

    auto result = pm.spawn(config);
    REQUIRE(result.has_value());
    CHECK(*result == 1000);

    CHECK(pm.spawnedConfigs().size() == 1);
    CHECK(pm.spawnedConfigs()[0].program == "/bin/echo");
}

TEST_CASE("MockProcessManager.spawn_custom_handler", "[platform][mock]")
{
    testing::MockProcessManager pm;
    pm.onSpawn(
        [](SpawnConfig const&) -> std::expected<core::platform::ProcessId, core::platform::PlatformError> {
            return std::unexpected(core::platform::PlatformError::ProgramNotFound);
        });

    SpawnConfig config;
    config.program = "/nonexistent";

    auto result = pm.spawn(config);
    CHECK(!result.has_value());
    CHECK(result.error() == core::platform::PlatformError::ProgramNotFound);
}

TEST_CASE("MockProcessManager.wait_default", "[platform][mock]")
{
    testing::MockProcessManager pm;
    auto result = pm.wait(1000);
    REQUIRE(result.has_value());
    CHECK(result->exitCode == 0);
}

TEST_CASE("MockProcessManager.sendSignal", "[platform][mock]")
{
    testing::MockProcessManager pm;
    auto result = pm.sendSignal(1000, SIGTERM);
    CHECK(result.has_value());
    CHECK(pm.sentSignals().size() == 1);
    CHECK(pm.sentSignals()[0].first == 1000);
    CHECK(pm.sentSignals()[0].second == SIGTERM);
}

TEST_CASE("takeEnded.ends_who_was_just_being_created", "[platform][mock]")
{
    // On macOS a signal for a group misses such a process, and says of a group in which all have ended that
    // it may not be signalled. Elsewhere one signal is enough.
    auto group = testing::MockProcessManager {};
    group.onSignal([&](auto, auto) -> std::expected<void, core::platform::PlatformError> {
        if (group.sentSignals().size() <= 2)
            return {};
        return std::unexpected(core::platform::PlatformError::SignalFailed);
    });

#if defined(__APPLE__)
    constexpr auto Expected = std::size_t { 3 };
#else
    constexpr auto Expected = std::size_t { 1 };
#endif
    CHECK(takeEnded(group, 1000, SignalReach::Group, GroupRest::Ends).has_value());
    CHECK(group.sentSignals().size() == Expected);
    CHECK(takeEnded(group, 1000, SignalReach::Group, GroupRest::GoesOn).has_value());
    CHECK(takeEnded(group, 1000, SignalReach::Process, GroupRest::Ends).has_value());
    CHECK(group.sentSignals().size() == Expected);
}

TEST_CASE("MockProcessProvider.basic", "[platform][mock]")
{
    testing::MockProcessProvider pp;
    pp.setProcesses(
        { { .pid = 1, .ppid = 0, .user = "root", .cpuPercent = 0.0, .memKb = 1024, .command = "init" } });

    auto const procs = pp.listProcesses();
    REQUIRE(procs.size() == 1);
    CHECK(procs[0].pid == 1);
    CHECK(procs[0].command == "init");
}

TEST_CASE("MockFileInfoProvider.basic", "[platform][mock]")
{
    core::platform::testing::MockFileInfoProvider fip;
    fip.setEntries("/tmp", { { .name = "foo.txt", .size = 42, .mode = 0644, .mtime = 0, .isDir = false } });

    auto const entries = fip.listDirectory("/tmp");
    REQUIRE(entries.size() == 1);
    CHECK(entries[0].name == "foo.txt");
    CHECK(entries[0].size == 42);

    auto const empty = fip.listDirectory("/nonexistent");
    CHECK(empty.empty());
}

TEST_CASE("ProcessManager.openFile_appends", "[platform]")
{
#if defined(_WIN32)
    auto& manager = WindowsProcessManager::instance();
#else
    auto& manager = PosixProcessManager::instance();
#endif
    auto const directory = core::testing::ScopedTempDir { "endo_append" };
    auto const path = directory / "file";
    auto const write = [](core::platform::NativeHandle output, std::string_view text) {
        CHECK(writeAll(output, text) == WriteResult::Complete);
    };
    auto const content = [&] {
        auto file = std::ifstream { path, std::ios::binary };
        return std::string { std::istreambuf_iterator<char> { file }, {} };
    };

    // Each write goes to the end, wherever the other handle has moved that.
    std::ofstream { path, std::ios::binary } << "0";
    auto const first = manager.openFile(path, O_WRONLY | O_CREAT | O_APPEND);
    auto const second = manager.openFile(path, O_WRONLY | O_APPEND);
    REQUIRE(first.has_value());
    REQUIRE(second.has_value());
    write(*first, "1");
    write(*second, "2");
    write(*first, "3");
    write(*second, "4");
    CHECK(content() == "01234");

    for (auto const flags: { O_WRONLY | O_APPEND | O_TRUNC, O_WRONLY | O_APPEND | O_TRUNC | O_CREAT })
    {
        auto const truncating = manager.openFile(path, flags);
        REQUIRE(truncating.has_value());
        CHECK(content().empty());
        write(*truncating, "5");
        write(*second, "6");
        write(*truncating, "7");
        CHECK(content() == "567");
        manager.closeHandle(*truncating);
    }
    manager.closeHandle(*first);
    manager.closeHandle(*second);
}

#if !defined(_WIN32)

TEST_CASE("PosixProcessManager.spawn_reports_that_the_program_did_not_start", "[platform]")
{
    auto const directory = core::testing::ScopedTempDir { "endo_spawn" };
    auto const script = directory / "script";
    std::ofstream { script } << "#!/nonexistent/interpreter\n";
    std::filesystem::permissions(script, std::filesystem::perms::owner_all);

    auto config = SpawnConfig {};
    config.program = script;
    auto const refused = PosixProcessManager::instance().spawn(config);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error() == core::platform::PlatformError::ExecFailed);

    config.program = directory / "missing";
    auto const missing = PosixProcessManager::instance().spawn(config);
    REQUIRE_FALSE(missing.has_value());
    CHECK(missing.error() == core::platform::PlatformError::ProgramNotFound);
}

namespace
{

/// Runs a script with `sh` and waits for it.
WaitResult runShell(std::string const& script, SpawnConfig config = {})
{
    config.program = "/bin/sh";
    config.arguments = { "-c", script };
    auto& manager = PosixProcessManager::instance();
    auto const pid = manager.spawn(config);
    REQUIRE(pid.has_value());
    auto const result = manager.wait(*pid);
    REQUIRE(result.has_value());
    return *result;
}

/// The content of a file.
std::string contentOf(std::filesystem::path const& path)
{
    auto stream = std::ifstream { path };
    return { std::istreambuf_iterator<char> { stream }, {} };
}

} // namespace

TEST_CASE("PosixProcessManager.spawn_restores_SIGPIPE", "[platform]")
{
    auto* const previous = std::signal(SIGPIPE, SIG_IGN);
    auto const result = runShell("kill -PIPE $$; exit 0");
    std::signal(SIGPIPE, previous);
    CHECK(result.signaled);
    CHECK(result.signal == SIGPIPE);
}

TEST_CASE("PosixProcessManager.child_gets_only_its_handles", "[platform]")
{
    // The last number that is allowed is one of them, and there are more than the system lists at once.
    constexpr auto Limit = 1000;
    auto before = rlimit {};
    REQUIRE(getrlimit(RLIMIT_NOFILE, &before) == 0);
    auto lower = before;
    lower.rlim_cur = Limit;
    REQUIRE(setrlimit(RLIMIT_NOFILE, &lower) == 0);

    auto const directory = core::testing::ScopedTempDir { "endo_handles" };
    auto& manager = PosixProcessManager::instance();
    auto const output = manager.openFile(directory / "output", O_WRONLY | O_CREAT);
    REQUIRE(output.has_value());
    auto handles = std::vector<int> {};
    for ([[maybe_unused]] auto const each: std::views::iota(0, 600))
        handles.push_back(dup(*output));
    for (auto const number: { Limit - 2, Limit - 1 })
        handles.push_back(fcntl(*output, F_DUPFD, number));
    CHECK(handles.back() == Limit - 1);

    // All that is open in the program, as far as the test knows of it.
    auto script = std::string { "for fd in" };
    for (auto const handle: handles)
        script += std::format(" {}", handle);
    script += "; do if [ -e /dev/fd/$fd ]; then echo $fd; fi; done";
    auto const openWith = [&](std::vector<core::platform::NativeHandle> keepOpen) {
        auto config = SpawnConfig {};
        config.stdoutFd = *output;
        config.keepOpenFds = std::move(keepOpen);
        REQUIRE(ftruncate(*output, 0) == 0);
        REQUIRE(lseek(*output, 0, SEEK_SET) == 0);
        CHECK(runShell(script, config).exitCode == 0);
        return contentOf(directory / "output");
    };
    CHECK(openWith({}).empty());
    CHECK(openWith({ handles[0], handles[500], Limit - 2 })
          == std::format("{}\n{}\n{}\n", handles[0], handles[500], Limit - 2));

    for (auto const handle: handles)
        manager.closeHandle(handle);
    manager.closeHandle(*output);
    CHECK(setrlimit(RLIMIT_NOFILE, &before) == 0);
}

TEST_CASE("PosixProcessManager.spawn_redirects_errors_to_the_old_output", "[platform]")
{
    auto const directory = core::testing::ScopedTempDir { "endo_redirect" };
    auto& manager = PosixProcessManager::instance();
    auto const oldOutput = manager.openFile(directory / "old", O_WRONLY | O_CREAT);
    auto const newOutput = manager.openFile(directory / "new", O_WRONLY | O_CREAT);
    REQUIRE(oldOutput.has_value());
    REQUIRE(newOutput.has_value());

    // As the shell does for `2>&1 > new`, while its own output goes to `old`.
    auto const saved = dup(STDOUT_FILENO);
    dup2(*oldOutput, STDOUT_FILENO);
    auto config = SpawnConfig {};
    config.stdoutFd = *newOutput;
    config.stderrFd = STDOUT_FILENO;
    auto const result = runShell("echo output; echo errors >&2", config);
    dup2(saved, STDOUT_FILENO);
    for (auto const fd: { saved, *oldOutput, *newOutput })
        manager.closeHandle(fd);

    CHECK(result.exitCode == 0);
    CHECK(contentOf(directory / "new") == "output\n");
    CHECK(contentOf(directory / "old") == "errors\n");
}

TEST_CASE("PosixProcessManager.openFile_says_why", "[platform]")
{
    using core::platform::PlatformError;

    auto const directory = core::testing::ScopedTempDir { "endo_open" };
    auto& manager = PosixProcessManager::instance();
    CHECK(manager.openFile(directory / "missing", O_RDONLY).error() == PlatformError::FileNotFound);
    CHECK(manager.openFile(directory.path(), O_WRONLY).error() == PlatformError::IoError);
    if (geteuid() == 0)
        SKIP("nothing is forbidden for root");
    std::ofstream { directory / "secret" } << "x";
    std::filesystem::permissions(directory / "secret", std::filesystem::perms::none);
    CHECK(manager.openFile(directory / "secret", O_RDONLY).error() == PlatformError::PermissionDenied);
}

#else

namespace
{

/// The configuration that runs a command with the command processor, without output.
SpawnConfig commandOf(std::string const& command, core::platform::NativeHandle nullDevice)
{
    auto config = SpawnConfig {};
    config.program = "cmd.exe";
    config.arguments = { "/d", "/c", command };
    config.stdinFd = nullDevice;
    config.stdoutFd = nullDevice;
    config.stderrFd = nullDevice;
    return config;
}

/// Ends a process and closes its handle.
struct ProcessEnder
{
    void operator()(HANDLE process) const noexcept
    {
        TerminateProcess(process, 1);
        CloseHandle(process);
    }
};

/// A process that ends with this handle at the latest, whatever becomes of the test.
using OwnedProcess = std::unique_ptr<void, ProcessEnder>;

/// Waits up to ten seconds until a process has started `ping`.
/// @param parent The process; nobody may have waited for it yet.
/// @return The `ping`, or null.
OwnedProcess pingOf(core::platform::ProcessId parent)
{
    for ([[maybe_unused]] auto const attempt: std::views::iota(0, 200))
    {
        auto* const snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        REQUIRE(snapshot != INVALID_HANDLE_VALUE);
        auto entry = PROCESSENTRY32W {};
        entry.dwSize = sizeof(entry);
        auto found = DWORD { 0 };
        auto hasEntry = Process32FirstW(snapshot, &entry) != 0;
        while (hasEntry && found == 0)
        {
            // The console host can be another child.
            if (entry.th32ParentProcessID == parent && lstrcmpiW(entry.szExeFile, L"ping.exe") == 0)
                found = entry.th32ProcessID;
            hasEntry = Process32NextW(snapshot, &entry) != 0;
        }
        CloseHandle(snapshot);
        if (found != 0)
            return OwnedProcess { OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, FALSE, found) };
        std::this_thread::sleep_for(std::chrono::milliseconds { 50 });
    }
    return nullptr;
}

} // namespace

TEST_CASE("WindowsProcessManager.group_ends_with_all_that_it_has_started", "[platform]")
{
    auto& manager = WindowsProcessManager::instance();
    auto const nullDevice = manager.openFile("NUL", O_RDWR);
    REQUIRE(nullDevice.has_value());
    auto const spawnGroup = [&](std::string const& command) {
        auto config = commandOf(command, *nullDevice);
        config.processGroup = 0;
        auto const pid = manager.spawn(config);
        REQUIRE(pid.has_value());
        return *pid;
    };
    auto const endGroup = [&](core::platform::ProcessId leader) {
        // As on POSIX, the negative number stands for the group.
        return manager.sendSignal(static_cast<core::platform::ProcessId>(-static_cast<std::int64_t>(leader)),
                                  SIGTERM);
    };
    constexpr auto Patience = DWORD { 10'000 };

    // The command processor waits for the program.
    auto const waiting = spawnGroup("ping -n 60 127.0.0.1");
    auto const child = pingOf(waiting);
    REQUIRE(child != nullptr);
    CHECK(endGroup(waiting).has_value());
    CHECK(WaitForSingleObject(child.get(), Patience) == WAIT_OBJECT_0);
    CHECK(manager.wait(waiting).has_value());

    // It has ended, but nobody has waited for it.
    auto const ended = spawnGroup("start /b ping -n 60 127.0.0.1");
    CHECK(manager.wait(ended, WaitFlag::KeepEnded).has_value());
    auto const left = pingOf(ended);
    REQUIRE(left != nullptr);
    CHECK(endGroup(ended).has_value());
    CHECK(WaitForSingleObject(left.get(), Patience) == WAIT_OBJECT_0);
    CHECK(manager.wait(ended).has_value());

    // Nobody ends the group, so what is in the background goes on.
    auto const alone = spawnGroup("start /b ping -n 60 127.0.0.1");
    CHECK(manager.wait(alone, WaitFlag::KeepEnded).has_value());
    auto const background = pingOf(alone);
    REQUIRE(background != nullptr);
    CHECK(manager.wait(alone).has_value());
    CHECK_FALSE(endGroup(alone).has_value());
    CHECK(WaitForSingleObject(background.get(), 500) == WAIT_TIMEOUT);
    manager.closeHandle(*nullDevice);
}

TEST_CASE("WindowsProcessManager.child_gets_only_its_handles", "[platform]")
{
    auto& manager = WindowsProcessManager::instance();
    auto const nullDevice = manager.openFile("NUL", O_RDWR);
    REQUIRE(nullDevice.has_value());
    auto const pipe = createPipe();
    REQUIRE(pipe.has_value());

    // It waits for about ten seconds, and must not hold the pipe open meanwhile.
    auto const pid = manager.spawn(commandOf("ping -n 11 127.0.0.1", *nullDevice));
    REQUIRE(pid.has_value());
    (*pipe)->closeWriter();
    auto buffer = char {};
    CHECK(core::platform::platformRead((*pipe)->reader(), &buffer, 1) == 0);
    auto const result = manager.wait(*pid, WaitFlag::NoHang);
    REQUIRE(result.has_value());
    CHECK(result->running);
    CHECK(manager.sendSignal(*pid, SIGTERM).has_value());
    CHECK(manager.wait(*pid).has_value());
    manager.closeHandle(*nullDevice);
}

TEST_CASE("WindowsProcessManager.several_threads", "[platform]")
{
    auto& manager = WindowsProcessManager::instance();
    auto const nullDevice = manager.openFile("NUL", O_RDWR);
    REQUIRE(nullDevice.has_value());
    auto exitCodes = std::array<int, 8> {};
    {
        auto threads = std::vector<std::jthread> {};
        for (auto const index: std::views::iota(0uz, exitCodes.size()))
            threads.emplace_back([&, index] {
                auto const pid = manager.spawn(commandOf(std::format("exit {}", index + 1), *nullDevice));
                if (auto const result = pid.and_then([&](auto id) { return manager.wait(id); }))
                    exitCodes.at(index) = result->exitCode;
            });
    }
    CHECK(exitCodes == std::array { 1, 2, 3, 4, 5, 6, 7, 8 });
    manager.closeHandle(*nullDevice);
}

TEST_CASE("WindowsProcessManager.batch_file_gets_its_arguments", "[platform]")
{
    auto const directory = core::testing::ScopedTempDir { "endo_batch" };
    std::ofstream { directory / "check.cmd" } << "@if \"%~1\"==\"x&exit 5\" exit 7\r\n@exit 9\r\n";
    auto config = SpawnConfig {};
    config.program = directory / "check.cmd";
    config.arguments = { "x&exit 5" };
    auto& manager = WindowsProcessManager::instance();
    auto const pid = manager.spawn(config);
    REQUIRE(pid.has_value());
    auto const result = manager.wait(*pid);
    REQUIRE(result.has_value());
    CHECK(result->exitCode == 7);
}

#endif

TEST_CASE("ProcessManager.signalGroup", "[platform][process]")
{
    auto manager = endo::platform::testing::MockProcessManager {};
    auto const signalled = [&](std::int64_t leader) {
        return manager.signalGroup(static_cast<core::platform::ProcessId>(leader), 15).has_value();
    };
    // To kill(), -1 stands for everybody, 0 for the group of endo, and 5 for one process.
    CHECK_FALSE(signalled(1));
    CHECK_FALSE(signalled(0));
    // On Windows, no process has a negative number: this would be a large one.
    if constexpr (std::is_signed_v<core::platform::ProcessId>)
        CHECK_FALSE(signalled(-5));
    CHECK(manager.sentSignals().empty());

    CHECK(signalled(2));
    REQUIRE(manager.sentSignals().size() == 1);
    CHECK(manager.sentSignals().front() == std::pair { static_cast<core::platform::ProcessId>(-2), 15 });
}
