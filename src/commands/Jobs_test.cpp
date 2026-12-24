// SPDX-License-Identifier: Apache-2.0
#include <core/platform/Types.hpp>
#include <core/testing/ScopedTempDir.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/interfaces/catch_interfaces_capture.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <format>
#include <iostream>
#include <ranges>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>

#include <commands/TestServices.hpp>
#include <platform/Pipe.hpp>
#include <platform/PosixCompat.hpp>
#include <platform/Process.hpp>
#include <platform/Streams.hpp>

#if !defined(_WIN32)
    #include <csignal>
#endif

// These run TestShell.cpp, which says what its lines mean.

using namespace std::chrono_literals;
using endo::commands::testing::nativeProcesses;

TEST_CASE("commands.Jobs.withoutTerminal")
{
    // As on Windows: jobs run in the background, and nothing can be stopped.
    auto const input = endo::commands::testing::newPipe();
    auto const output = endo::commands::testing::newPipe();
    auto config = endo::platform::SpawnConfig {};
    config.program = ENDO_TEST_SHELL;
    config.stdinFd = input->reader();
    config.stdoutFd = output->writer();
    auto const shell = nativeProcesses().spawn(config);
    REQUIRE(shell);
    input->closeReader();
    output->closeWriter();
    REQUIRE(endo::platform::writeAll(input->writer(),
                                     "P exit 3 &\n"
                                     "wait 1\n"
                                     "input text cat | P copy &\n"
                                     "cd / &\n"
                                     "wait\n"
                                     "news\n"
                                     "jobs\n"
                                     "P x\n"
                                     "script P x &\n")
            == endo::platform::WriteResult::Complete);
    input->closeWriter();
    auto const text = endo::commands::testing::readAll(*output);
    CHECK(nativeProcesses().wait(*shell));
    INFO(text);
    CHECK(text.contains(std::format("=> 3: '{}' failed with exit code 3", ENDO_TEST_PROGRAM)));
    CHECK(text.contains("text\n"));
    CHECK(text.contains("=> 126: 'cd' cannot run in the background"));
    CHECK(text.contains("=> [1]+ ended input text cat | P copy &; "));
    CHECK(text.contains("=> none"));
    CHECK(text.contains("[x]\n=> ok: "));
    CHECK(text.contains("=> 126: nothing can run in the background here"));
}

#if !defined(_WIN32)

namespace
{

/// The shell of the tests in a terminal, and the user in front of it.
class Terminal
{
  public:
    /// @param variables Set for the shell.
    explicit Terminal(endo::platform::EnvironmentOverlay const& variables = {}):
        _keyboard { posix_openpt(O_RDWR | O_NOCTTY) }
    {
        REQUIRE(_keyboard >= 0);
        REQUIRE(grantpt(_keyboard) == 0);
        REQUIRE(unlockpt(_keyboard) == 0);
        auto const device = open(ptsname(_keyboard), O_RDWR | O_NOCTTY);
        REQUIRE(device >= 0);
        auto config = endo::platform::SpawnConfig {};
        config.program = ENDO_TEST_SHELL;
        config.stdinFd = device;
        config.stdoutFd = device;
        config.stderrFd = device;
        config.environmentOverlay = variables;
        auto const shell = nativeProcesses().spawn(config);
        close(device);
        REQUIRE(shell);
        _shell = *shell;
        expect("$ ");
    }

    ~Terminal()
    {
        // What it has started loses its terminal and ends, or ends by itself soon.
        std::ignore = nativeProcesses().sendSignal(_shell, SIGKILL);
        // First, since on macOS a process ends only once its terminal has shown all of its output.
        close(_keyboard);
        auto const deadline = std::chrono::steady_clock::now() + 60s;
        while (std::chrono::steady_clock::now() < deadline)
        {
            auto const end = nativeProcesses().wait(_shell, endo::platform::WaitFlag::NoHang);
            if (!end || !end->running)
                return;
            std::this_thread::sleep_for(5ms);
        }
        std::cerr << std::format(
            "The shell of '{}', process {}, is still there 20 s after SIGKILL: the system "
            "does not let it go.\n",
            Catch::getResultCapture().getCurrentTestName(),
            _shell)
                  << std::flush;
    }

    Terminal(Terminal const&) = delete;
    Terminal(Terminal&&) = delete;
    Terminal& operator=(Terminal const&) = delete;
    Terminal& operator=(Terminal&&) = delete;

    /// Presses keys.
    void type(std::string_view keys) const
    {
        REQUIRE(endo::platform::writeAll(_keyboard, keys) == endo::platform::WriteResult::Complete);
    }

    /// Waits until a text appears, and forgets everything up to it.
    void expect(std::string_view text)
    {
        auto const deadline = std::chrono::steady_clock::now() + 60s;
        while (true)
        {
            if (auto const position = _screen.find(text); position != std::string::npos)
            {
                _screen.erase(0, position + text.size());
                return;
            }
            INFO("waiting for: " << text);
            INFO("on the screen: " << _screen);
            REQUIRE(std::chrono::steady_clock::now() < deadline);
            if (endo::platform::waitForInput(_keyboard, 100ms) != endo::platform::InputState::Ready)
                continue;
            auto buffer = std::array<char, 1024> {};
            auto const count = read(_keyboard, buffer.data(), buffer.size());
            REQUIRE(count > 0);
            _screen.append(buffer.data(), static_cast<std::size_t>(count));
        }
    }

    /// Runs a line and waits for what becomes of it.
    void run(std::string_view line, std::string_view result)
    {
        type(std::format("{}\n", line));
        expect(std::format("=> {}", result));
        expect("$ ");
    }

  private:
    int _keyboard;
    core::platform::ProcessId _shell = core::platform::InvalidProcessId;
    std::string _screen;
};

constexpr auto CtrlC = std::string_view { "\x03" };
constexpr auto CtrlD = std::string_view { "\x04" };
constexpr auto CtrlZ = std::string_view { "\x1A" };

/// What a stopped job gives.
std::string stopped(std::string_view text)
{
    // The same on every system, also where SIGTSTP has another number.
    return std::format("148: '{}' was stopped", text);
}

} // namespace

TEST_CASE("commands.Jobs.foregroundOwnsTerminal")
{
    auto terminal = Terminal {};
    terminal.type("P terminal\n");
    terminal.expect("\nmine");
    terminal.expect("=> ok: ");
    // Endo has it again.
    terminal.run("script P terminal", "ok: ");
    // A command in the pipeline reads from it as well.
    terminal.type("cat | P copy\n");
    terminal.expect("::");
    terminal.type("some text\n");
    terminal.expect("\nsome text\r\nsome text");
    terminal.type(CtrlD);
    terminal.expect("=> ok: ");
}

TEST_CASE("commands.Jobs.readsBeforeTheShellGoesOn")
{
    // The program runs already when the shell has only just started it, and must own the terminal by then.
    // Otherwise the system stops it, and on macOS its read fails when it goes on.
    auto terminal = Terminal { { { "ENDO_TEST_GAP", "late-shell" } } };
    for (auto const* const line: { "P copy", "P copy | cat" })
    {
        terminal.type(std::format("{}\n", line));
        terminal.expect("::");
        terminal.type("first\n");
        terminal.expect("\nfirst\r\nfirst");
        terminal.type(CtrlD);
        terminal.expect("=> ok: ");
    }
}

TEST_CASE("commands.Jobs.stagesStartWithoutWaiting")
{
    // The first one ends only once the last one has made a file, so they have to run at the same time.
    auto const directory = core::testing::ScopedTempDir { "endo_job" };
    auto terminal = Terminal {};
    for (auto const* const last: { "P wait 0", "tee" })
    {
        auto const file = (directory / std::string { last }.substr(0, 1)).string();
        terminal.type(std::format("P until {0} | cat | {1} {0}\n", file, last));
        terminal.expect("=> ok: ");
    }
}

TEST_CASE("commands.Jobs.stopAndContinue")
{
    auto terminal = Terminal {};
    terminal.type("cat | P copy\n");
    terminal.expect("::");
    terminal.type("first\n");
    terminal.expect("\nfirst\r\nfirst");
    terminal.type(CtrlZ);
    terminal.expect("=> " + stopped("cat | P copy"));
    terminal.run("jobs", "[1]+ stopped cat | P copy; ");

    terminal.type("fg\n");
    terminal.expect("::");
    terminal.type("second\n");
    terminal.expect("\nsecond\r\nsecond");
    terminal.type(CtrlD);
    terminal.expect("=> ok: ");
    terminal.run("jobs", "none");
    terminal.run("fg", "1: there is no job");
}

TEST_CASE("commands.Jobs.systemProgram")
{
    // The command does not know the word, so this is a program, which can be stopped.
    auto const directory = core::testing::ScopedTempDir { "endo_jobs" };
    std::filesystem::copy_file(ENDO_TEST_PROGRAM, directory / "ps");
    auto terminal = Terminal { { { "PATH", directory.string() } } };
    terminal.type("ps suspend\n");
    terminal.expect("=> " + stopped("ps suspend"));
    terminal.type("fg\n");
    terminal.expect("continued");
    terminal.expect("=> ok: ");
}

TEST_CASE("commands.Jobs.commandsOfThePrompt")
{
    auto terminal = Terminal {};
    terminal.type("cat | P copy\n");
    terminal.expect("::");
    terminal.type("first\n");
    terminal.expect("\nfirst\r\nfirst");
    terminal.type(CtrlZ);
    terminal.expect("=> " + stopped("cat | P copy"));
    terminal.type("prompt jobs\n");
    terminal.expect("[1]+ Stopped\tcat | P copy\r\n");
    terminal.expect("=> ok: ");
    // A job can read what `jobs` prints.
    terminal.type("prompt jobs | P copy\n");
    terminal.expect("[1]+ Stopped");
    terminal.expect("=> ok: ");

    // The name of the job comes before anything that it writes.
    terminal.type("prompt fg %1\n");
    terminal.expect("\ncat | P copy\r\n");
    terminal.type("text\n");
    terminal.expect("text\r\ntext");
    terminal.type(CtrlZ);
    terminal.expect("=> " + stopped("cat | P copy"));
    terminal.type("prompt bg\n");
    terminal.expect("[1]+ cat | P copy &\r\n");
    terminal.expect("=> ok: ");
    // It reads from the terminal in the background, so it is stopped again.
    terminal.type("prompt wait 1\n");
    terminal.expect("=> " + stopped("cat | P copy"));

    // Ctrl-C ends the waiting in one case and the job in the other.
    terminal.run("P wait 20000 &", "ok: ");
    terminal.type("prompt wait 2\n");
    terminal.expect("::");
    terminal.type(CtrlC);
    terminal.expect("=> interrupted");
    terminal.type("prompt fg 2\n");
    terminal.expect("P wait 20000 &\r\n");
    terminal.type(CtrlC);
    terminal.expect("=> interrupted");
    // A job that has ended gives its end once more, and is gone then.
    terminal.run("P exit 3 &", "ok: ");
    terminal.run("sleep 1", "ok: ");
    terminal.type("prompt fg 2\n");
    terminal.expect("=> 3: ");
    terminal.type("prompt fg 2\n");
    terminal.expect("=> 1: ");
}

TEST_CASE("commands.Jobs.oneStageStops")
{
    // The other one would write for ever.
    auto terminal = Terminal {};
    terminal.type("P endless | P suspend\n");
    terminal.expect("=> " + stopped("P endless | P suspend"));
    terminal.type("fg 1\n");
    terminal.expect("continued");
    terminal.expect("=> ok: ");
}

TEST_CASE("commands.Jobs.background")
{
    auto terminal = Terminal {};
    terminal.run("P wait 1500 &", "ok: ");
    terminal.run("sleep 20 &", "ok: ");
    terminal.run("jobs", "[1]- running P wait 1500 &; [2]+ running sleep 20 &; ");
    terminal.run("wait 1", "ok: ");
    // It is not in the foreground, so the key ends only the waiting.
    terminal.type("wait\n");
    terminal.expect("::");
    terminal.type(CtrlC);
    terminal.expect("=> interrupted");
    terminal.run("news", "[2]+ running sleep 20 &; ");
    terminal.run("kill %2", "ok: ");
    terminal.run("wait 2", "143: 'sleep' was ended by signal 15");
    // Who reads from the terminal in the background is stopped, and waiting for that ends.
    terminal.run("P copy &", "ok: ");
    terminal.run("wait 1", stopped("P copy &"));
}

TEST_CASE("commands.Jobs.terminalMode")
{
    auto terminal = Terminal {};
    terminal.run("echo?", "echo");
    terminal.run("P silent 9", std::format("137: '{}' was ended by signal 9", ENDO_TEST_PROGRAM));
    terminal.run("echo?", "echo");
    // The end of a program whose output nobody wants is no failure, but its settings are gone as well.
    terminal.run("P silent 13 | cat", "ok: ");
    terminal.run("echo?", "echo");
    // `stty` changes it for good.
    terminal.run("P silent 0", "ok: ");
    terminal.run("echo?", "no echo");
}

TEST_CASE("commands.Jobs.interruptEndsLoop")
{
    auto terminal = Terminal {};
    for (auto const* const line:
         { "loop P wait 3000", "loop timeout 9 P wait 3000", "loop sleep 3 | P copy" })
    {
        terminal.type(std::format("{}\n", line));
        terminal.expect("::");
        // The program should have started. If not, endo gets the key itself, which has the same result.
        std::this_thread::sleep_for(500ms);
        terminal.type(CtrlC);
        terminal.expect("=> interrupted in round 1");
    }
}

TEST_CASE("commands.Jobs.interruptBetweenTwoProcesses")
{
    // TestShell.cpp describes the two moments. In both, no process that ends by the key has it yet.
    for (auto const& [gap, line]: { std::pair { "job", "loop P wait 1000\n" },
                                    std::pair { "timeout", "loop timeout 9 P wait 1000\n" } })
    {
        INFO("gap: " << gap);
        auto terminal = Terminal { { { "ENDO_TEST_GAP", gap } } };
        terminal.type(line);
        terminal.expect("gap");
        terminal.type(CtrlC);
        terminal.expect("=> interrupted in round 1");
    }
}

TEST_CASE("commands.Jobs.interruptUnderTimeout")
{
    // The program handles the first key, and `timeout` stays with it.
    auto const directory = core::testing::ScopedTempDir { "endo_jobs" };
    auto const ready = directory / "ready";
    auto terminal = Terminal {};
    terminal.type(std::format("timeout 60 P interrupts {}\n", ready.string()));
    auto const waitFor = [](std::filesystem::path const& file) {
        auto const deadline = std::chrono::steady_clock::now() + 60s;
        while (!std::filesystem::exists(file) && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(10ms);
        INFO("waiting for the file " << file);
        REQUIRE(std::filesystem::exists(file));
    };
    waitFor(ready);
    terminal.type(CtrlC);
    waitFor(directory / "ready.first");
    // For `timeout`, which gets each key too.
    std::this_thread::sleep_for(300ms);
    terminal.type(CtrlC);
    terminal.expect("two\r\n=> ok: ");
}

TEST_CASE("commands.Jobs.continuedInBackground")
{
    // By endo, and by somebody else.
    auto terminal = Terminal {};
    for (auto const* const line: { "bg", "continue 1" })
    {
        terminal.type("P ready-wait 6000\n");
        terminal.expect("\nready");
        terminal.type(CtrlZ);
        terminal.expect("=> " + stopped("P ready-wait 6000"));
        terminal.run(line, "[1]+ running P ready-wait 6000; ");
        terminal.run("kill %1", "ok: ");
        terminal.run("wait 1", std::format("143: '{}' was ended by signal 15", ENDO_TEST_PROGRAM));
    }
}

TEST_CASE("commands.Jobs.waitRightAfterKill")
{
    // Both lines are there at once, so endo has not noticed yet that the job goes on.
    auto terminal = Terminal {};
    for (auto const& [line, result]:
         { std::pair { std::string { "kill %1" },
                       std::format("143: '{}' was ended by signal 15", ENDO_TEST_PROGRAM) },
           std::pair { std::string { "kill -CONT %1" }, std::string { "ok: " } } })
    {
        terminal.type("P ready-wait 1500\n");
        terminal.expect("\nready");
        terminal.type(CtrlZ);
        terminal.expect("=> " + stopped("P ready-wait 1500"));
        terminal.expect("$ ");
        terminal.type(std::format("{}\nwait 1\n", line));
        terminal.expect("=> ok: ");
        terminal.expect("=> " + result);
        terminal.expect("$ ");
    }
}

TEST_CASE("commands.Jobs.lookRightAfterKill")
{
    // A process that is about to end is not stopped any more, although it cannot be waited for yet.
    using endo::platform::WaitFlag;
    auto& manager = nativeProcesses();
    auto config = endo::platform::SpawnConfig {};
    config.program = ENDO_TEST_PROGRAM;
    config.arguments = { "wait", "15000" };
    for (auto const each: std::views::iota(0, 10))
    {
        INFO("round " << each);
        auto const process = manager.spawn(config);
        REQUIRE(process);
        REQUIRE(manager.sendSignal(*process, SIGSTOP));
        auto const stop = manager.wait(*process, WaitFlag::Untraced);
        REQUIRE(stop);
        REQUIRE(stop->stopped);
        REQUIRE(manager.sendSignal(*process, SIGTERM));
        REQUIRE(manager.sendSignal(*process, SIGCONT));

        auto const flags = endo::platform::WaitFlags { WaitFlag::NoHang } | WaitFlag::Untraced;
        auto const look = manager.wait(*process, flags | WaitFlag::Continued);
        REQUIRE(look);
        CHECK_FALSE(look->running);
        CHECK_FALSE(look->stopped);
        if (look->signaled)
            continue;
        auto const end = manager.wait(*process);
        REQUIRE(end);
        CHECK(end->signal == SIGTERM);
    }
}

TEST_CASE("commands.Jobs.signals")
{
    auto terminal = Terminal {};
    terminal.type("P ready-wait 9000\n");
    terminal.expect("\nready");
    terminal.type(CtrlZ);
    terminal.expect("$ ");
    terminal.run("signal", std::format("148 by {}, stopped", SIGTSTP));
    terminal.run("signal", "none");

    // Both end: the one that is stopped, and the one in the background.
    terminal.type("P wait 9000 &\n");
    terminal.expect("$ ");
    terminal.run("hangup", "ok");
    terminal.run("wait 1", "129: ");
    terminal.run("wait 2", "129: ");
    terminal.run("P exit 3", "3: ");
    terminal.run("signal", "none");
}

TEST_CASE("commands.Jobs.none")
{
    auto terminal = Terminal {};
    // Only commands: Ctrl-Z does nothing.
    terminal.type("sleep 1\n");
    terminal.expect("::");
    std::this_thread::sleep_for(200ms);
    terminal.type(CtrlZ);
    terminal.expect("=> ok: ");
    // Nobody could continue a captured program, and in scripts all is as without jobs.
    terminal.run("capture P suspend-key", "ok: ignored");
    terminal.run("script capture P suspend-key", "ok: stops");
}

#endif
