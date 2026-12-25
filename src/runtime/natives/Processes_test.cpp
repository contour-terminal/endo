// SPDX-License-Identifier: Apache-2.0
#include <core/platform/NativeFileSystem.hpp>
#include <core/platform/testing/InMemoryFileSystem.hpp>
#include <core/platform/testing/TestProcessEnvironment.hpp>
#include <core/testing/ScopedTempDir.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <bit>
#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <limits>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <commands/DetachedStreams.hpp>
#include <platform/Pipe.hpp>
#include <platform/testing/MockProcessManager.hpp>
#include <platform/testing/MockProcessProvider.hpp>
#include <runtime/natives/Clock.hpp>
#include <runtime/natives/Processes.hpp>

using namespace endo::runtime;
using namespace std::string_literals;
using core::platform::PlatformError;
using endo::platform::ProcessEntry;
using endo::platform::WaitResult;

namespace
{

/// The number of the own process in these tests.
constexpr auto OwnProcess = int64_t { 50 };

/// Notes the signals instead of sending them.
class FakeControl final: public natives::ProcessControl
{
  public:
    [[nodiscard]] int64_t ownProcess() const override { return OwnProcess; }

    [[nodiscard]] std::expected<void, std::string> send(int64_t process, int64_t signal) override
    {
        sent.emplace_back(process, signal);
        return {};
    }

    std::vector<std::pair<int64_t, int64_t>> sent; ///< The processes and their signals.
};

/// Does not wait.
class NoPauser final: public natives::Pauser
{
  public:
    void pause(std::chrono::milliseconds /*duration*/) override {}
};

bool goOn()
{
    return false;
}

/// Processes that only the test sees, and the programs `/bin/tool` and `/bin/text`, which cannot be executed.
struct Fixture
{
    core::platform::testing::TestProcessEnvironment variables;
    core::platform::testing::InMemoryFileSystem files;
    natives::Environment environment { variables, files, {} };
    endo::platform::testing::MockProcessManager manager;
    endo::platform::testing::MockProcessProvider provider;
    FakeControl control;
    NoPauser pauser;
    natives::Processes processes { { .environment = environment,
                                     .files = files,
                                     .manager = manager,
                                     .provider = provider,
                                     .control = control,
                                     .pauser = pauser } };

    Fixture()
    {
        REQUIRE(variables.set("PATH", "/bin"));
        REQUIRE(files.writeFile("/bin/tool", ""));
        REQUIRE(files.setPermissions("/bin/tool", std::filesystem::perms { 0755 }));
        REQUIRE(files.writeFile("/bin/text", ""));
        REQUIRE(files.setPermissions("/bin/text", std::filesystem::perms { 0644 }));
    }

    /// The code of the error of a program, or 0 if there is none.
    int64_t run(std::string_view program, std::vector<std::string> const& arguments = {})
    {
        auto const result = processes.exec(program, arguments, goOn);
        REQUIRE(result);
        return *result ? 0 : result->error().code;
    }
};

} // namespace

TEST_CASE("natives.Processes.exec")
{
    auto fixture = Fixture {};
    CHECK(fixture.run("tool", { "a", "b c" }) == 0);
    REQUIRE(fixture.manager.spawnedConfigs().size() == 1);
    CHECK(fixture.manager.spawnedConfigs().front().program == "/bin/tool");
    CHECK(fixture.manager.spawnedConfigs().front().arguments == std::vector { "a"s, "b c"s });
}

TEST_CASE("natives.Processes.exec.webAssembly")
{
    auto fixture = Fixture {};
    REQUIRE(fixture.files.writeFile("/bin/tool", "\0asm\1\0\0\0"s));
    CHECK(fixture.run("tool", { "a" }) == 0);
    REQUIRE(fixture.manager.spawnedConfigs().size() == 1);
    CHECK(fixture.manager.spawnedConfigs().front().program == "endo");
    // The search puts the separator of the system between the folder and the name.
    auto const file = (std::filesystem::path { "/bin" } / "tool").string();
    CHECK(fixture.manager.spawnedConfigs().front().arguments
          == std::vector { "wasm"s, "run"s, "--"s, file, "a"s });
}

TEST_CASE("natives.Processes.exec.streams")
{
    auto fixture = Fixture {};
    auto const pipe = endo::platform::createPipe();
    REQUIRE(pipe.has_value());
    auto processes = natives::Processes { { .environment = fixture.environment,
                                            .files = fixture.files,
                                            .manager = fixture.manager,
                                            .provider = fixture.provider,
                                            .control = fixture.control,
                                            .pauser = fixture.pauser,
                                            .streams = { .input = (*pipe)->reader(),
                                                         .output = (*pipe)->writer(),
                                                         .errors = core::platform::InvalidHandle } } };
    REQUIRE(processes.exec("tool", {}, goOn).has_value());
    auto const& config = fixture.manager.spawnedConfigs().front();
    CHECK(config.stdinFd == (*pipe)->reader());
    CHECK(config.stdoutFd == (*pipe)->writer());
}

TEST_CASE("natives.Processes.exec.errors")
{
    auto fixture = Fixture {};
    CHECK(fixture.run("missing") == 127);
    CHECK(fixture.run("/bin/missing") == 127);
    CHECK(fixture.run("/bin/text") == 126);
    CHECK(fixture.run("tool", { "a\0b"s }) == 126);
    CHECK(fixture.manager.spawnedConfigs().empty());

    fixture.manager.onWait([](auto, auto) { return WaitResult { .exitCode = 3 }; });
    CHECK(fixture.run("tool") == 3);
    // Windows has this exit code, a number without a sign.
    fixture.manager.onWait([](auto, auto) { return WaitResult { .exitCode = -1 }; });
    CHECK(fixture.run("tool") == 4'294'967'295);
    fixture.manager.onWait(
        [](auto, auto) { return WaitResult { .exitCode = 137, .signaled = true, .signal = 9 }; });
    CHECK(fixture.run("tool") == 137);
    // Without a press of Ctrl-C, this is an exit code like any other.
    fixture.manager.onWait([](auto, auto) { return WaitResult { .exitCode = 130 }; });
    CHECK(fixture.run("tool") == 130);
    fixture.manager.onWait([](auto, auto) { return std::unexpected(PlatformError::WaitFailed); });
    CHECK(fixture.run("tool") == 1);
    fixture.manager.onSpawn([](auto const&) { return std::unexpected(PlatformError::ForkFailed); });
    CHECK(fixture.run("tool") == 126);
}

#if !defined(_WIN32)

TEST_CASE("natives.Processes.exec.realProgram")
{
    auto const directory = core::testing::ScopedTempDir { "endo_natives_exec" };
    auto const script = directory / "script";
    std::ofstream { script } << "#!/nonexistent/interpreter\n";
    std::filesystem::permissions(script, std::filesystem::perms::owner_all);

    auto variables = core::platform::testing::TestProcessEnvironment {};
    auto const files = core::platform::NativeFileSystem {};
    auto const environment = natives::Environment { variables, files, {} };
    auto const provider = endo::platform::testing::MockProcessProvider {};
    auto control = FakeControl {};
    auto pauser = NoPauser {};
    auto processes = natives::Processes { { .environment = environment,
                                            .files = files,
                                            .manager = endo::platform::PosixProcessManager::instance(),
                                            .provider = provider,
                                            .control = control,
                                            .pauser = pauser } };
    auto const refused = processes.exec(script.string(), {}, goOn);
    REQUIRE(refused);
    REQUIRE_FALSE(*refused);
    CHECK(refused->error().code == 126);

    auto const started = processes.exec("/bin/sh", std::array { "-c"s, "exit 7"s }, goOn);
    REQUIRE(started);
    REQUIRE_FALSE(*started);
    CHECK(started->error().code == 7);
}

#endif

TEST_CASE("natives.Processes.exec.stop")
{
    // Ctrl-C is pressed once, while the program runs.
    auto const run = [](WaitResult const& ending) {
        auto fixture = Fixture {};
        auto isPressed = false;
        fixture.manager.onWait([&](auto, auto) {
            isPressed = true;
            return ending;
        });
        auto const result =
            fixture.processes.exec("tool", {}, [&] { return std::exchange(isPressed, false); });
        CHECK_FALSE(isPressed);
        CHECK(fixture.manager.sentSignals().empty());
        return result;
    };
    CHECK_FALSE(run(WaitResult { .exitCode = 130, .signaled = true, .signal = 2 }));
    CHECK_FALSE(run(WaitResult { .exitCode = 130 }));
    CHECK_FALSE(run(WaitResult { .exitCode = std::bit_cast<int>(0xC000'013AU) }));

    auto const handled = run(WaitResult {});
    REQUIRE(handled);
    CHECK(*handled);
}

TEST_CASE("natives.Processes.exec.stop_before_start")
{
    auto fixture = Fixture {};
    CHECK_FALSE(fixture.processes.exec("tool", {}, [] { return true; }));
    CHECK(fixture.manager.spawnedConfigs().empty());
}

TEST_CASE("natives.Processes.exec.press_after_end")
{
    // The program has ended when wait() returns. A single wait that blocks leaves no pause in which a press
    // could come that is taken for one that the program has dealt with.
    auto fixture = Fixture {};
    auto events = std::string {};
    fixture.manager.onWait([&](auto, endo::platform::WaitFlags flags) {
        events += flags.test(endo::platform::WaitFlag::NoHang) ? "look " : "wait ";
        return WaitResult {};
    });
    auto isPressed = false;
    auto const stop = [&] {
        events += "question ";
        return std::exchange(isPressed, false);
    };
    auto const result = fixture.processes.exec("tool", {}, stop);
    isPressed = true;
    REQUIRE(result);
    CHECK(*result);
    CHECK(events == "question wait question ");
    // The press is still there for whoever asks next.
    CHECK(stop());
}

TEST_CASE("natives.Processes.exec.late_press")
{
    // The program has ended by Ctrl-C before endo itself learns of the press.
    auto fixture = Fixture {};
    fixture.manager.onWait(
        [](auto, auto) { return WaitResult { .exitCode = 130, .signaled = true, .signal = 2 }; });
    auto questions = 0;
    CHECK_FALSE(fixture.processes.exec("tool", {}, [&] { return ++questions == 4; }));
}

TEST_CASE("natives.Processes.list")
{
    auto fixture = Fixture {};
    fixture.provider.setProcesses({
        ProcessEntry {
            .pid = 70, .ppid = 1, .user = "me", .cpuPercent = 1.5, .memKb = 2, .command = "tool\xFF" },
        ProcessEntry { .pid = 3, .ppid = 1, .user = "", .cpuPercent = 0, .memKb = 0, .command = "" },
    });
    auto const answer = fixture.processes.list([] { return false; });
    REQUIRE(answer.has_value());
    auto const& list = *answer;
    REQUIRE(list.size() == 3);
    CHECK(list[0].pid == 3);
    CHECK(list[1].pid == OwnProcess);
    CHECK(list[2].pid == 70);
    CHECK(list[2].ppid == 1);
    CHECK(list[2].user == "me");
    CHECK(list[2].cpu == 1.5);
    CHECK(list[2].mem == 2048);
    CHECK(list[2].command == "tool\uFFFD");
}

TEST_CASE("natives.Processes.list.stopped")
{
    auto fixture = Fixture {};
    CHECK_FALSE(fixture.processes.list([] { return true; }).has_value());
}

TEST_CASE("natives.Processes.signal")
{
    auto fixture = Fixture {};
    CHECK(fixture.processes.kill(70));
    CHECK(fixture.processes.signal(2, 71));
    CHECK_FALSE(fixture.processes.kill(0));
    CHECK_FALSE(fixture.processes.signal(0, -1));
    CHECK(fixture.control.sent == std::vector<std::pair<int64_t, int64_t>> { { 70, 15 }, { 71, 2 } });
}

TEST_CASE("natives.Processes.nativeControl")
{
    // Signal 0 only asks, and the other numbers reach nobody.
    auto const control = natives::nativeProcessControl();
    CHECK(control->send(control->ownProcess(), 0));
    CHECK_FALSE(control->send(control->ownProcess(), 1'000));
    CHECK_FALSE(control->send(std::numeric_limits<int64_t>::max(), 0));
}

TEST_CASE("natives.Processes.execDetached")
{
#if defined(_WIN32)
    SKIP("there is no shell");
#else
    auto fixture = Fixture {};
    auto files = core::platform::NativeFileSystem {};
    auto const environment = natives::Environment { fixture.variables, files, {} };
    auto pauser = natives::ThreadPauser {};
    auto processes = natives::Processes { { .environment = environment,
                                            .files = files,
                                            .manager = endo::platform::PosixProcessManager::instance(),
                                            .provider = fixture.provider,
                                            .control = fixture.control,
                                            .pauser = pauser } };
    auto errors = std::string {};
    auto const run = [&](std::string const& script, natives::StopQuestion const& stop) {
        return processes.execDetached("/bin/sh", std::array { "-c"s, script }, stop, errors);
    };
    // It can read nothing.
    auto const failed = run("cat; echo error >&2; exit 7", goOn);
    REQUIRE(failed.has_value());
    REQUIRE(!failed->has_value());
    CHECK(failed->error().code == 7);
    CHECK(errors == "error\n");

    // More than is kept, and more than fits into a pipe.
    CHECK(run("head -c 200000 /dev/zero >&2", goOn).has_value());
    CHECK(errors.size() == endo::commands::CollectedErrorsLimit);

    auto const start = std::chrono::steady_clock::now();
    CHECK_FALSE(run("sleep 30", [&] {
                    return std::chrono::steady_clock::now() - start > std::chrono::milliseconds { 100 };
                }).has_value());
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds { 25 });

    // A process that is left writes the second file, and ends by itself before this test does.
    auto const directory = core::testing::ScopedTempDir { "endo_exec" };
    auto const ready = (directory / "ready").string();
    auto const left = (directory / "left").string();
    CHECK_FALSE(
        run(std::format("(trap '' TERM; echo x > '{}'; sleep 3; echo x > '{}') & wait", ready, left), [&] {
            return files.exists(ready);
        }).has_value());
    std::this_thread::sleep_for(std::chrono::milliseconds { 3500 });
    CHECK_FALSE(files.exists(left));
#endif
}
