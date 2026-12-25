// SPDX-License-Identifier: Apache-2.0

/// @file CtrlC_test.cpp
/// Ctrl-C while the program endo runs a file, on a terminal and as a signal. Only endo and what it has
/// started get the signal: each test runs it in a session, and so in a process group, of its own.

#include <core/platform/NativeFileSystem.hpp>
#include <core/platform/Types.hpp>
#include <core/testing/ScopedTempDir.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <vector>

#include <sys/ioctl.h>
#include <sys/wait.h>

#include <fcntl.h>
#include <unistd.h>

#include <platform/Streams.hpp>

using namespace std::chrono_literals;

namespace
{

/// What SIGINT does when endo starts.
enum class AtStart : uint8_t
{
    Ends,    ///< As usual.
    Ignored, ///< Nothing, as sh wants it for `endo FILE &`.
};

/// How long something may take that has to happen. On a busy machine, a debug build needs 20 seconds to
/// start.
constexpr auto Patience = 120s;

/// The program endo on a terminal of its own, and the user in front of it.
class Endo
{
  public:
    /// @param arguments What to start it with.
    /// @param atStart What SIGINT does.
    explicit Endo(std::vector<std::string> const& arguments, AtStart atStart = AtStart::Ends):
        _keyboard { posix_openpt(O_RDWR | O_NOCTTY) }
    {
        REQUIRE(_keyboard >= 0);
        REQUIRE(fcntl(_keyboard, F_SETFD, FD_CLOEXEC) == 0);
        REQUIRE(grantpt(_keyboard) == 0);
        REQUIRE(unlockpt(_keyboard) == 0);
        auto const terminal = open(ptsname(_keyboard), O_RDWR | O_NOCTTY | O_CLOEXEC);
        REQUIRE(terminal >= 0);
        auto texts = std::vector<std::string> { ENDO_PROGRAM };
        texts.insert(texts.end(), arguments.begin(), arguments.end());
        auto pointers = std::vector<char*> {};
        for (auto& text: texts)
            pointers.push_back(text.data());
        pointers.push_back(nullptr);

        _process = fork();
        if (_process == 0)
        {
            std::ignore = std::signal(SIGINT, atStart == AtStart::Ignored ? SIG_IGN : SIG_DFL);
            setsid();
            ioctl(terminal, TIOCSCTTY, 0);
            for (auto const stream: { STDIN_FILENO, STDOUT_FILENO, STDERR_FILENO })
                dup2(terminal, stream);
            execv(pointers.front(), pointers.data());
            _exit(EXIT_FAILURE);
        }
        close(terminal);
        REQUIRE(_process > 0);
    }

    ~Endo()
    {
        if (!_hasEnded)
            kill(_process, SIGKILL);
        // First, since on macOS a process ends only once its terminal has shown all of its output.
        close(_keyboard);
        if (!_hasEnded)
            waitpid(_process, nullptr, 0);
    }

    Endo(Endo const&) = delete;
    Endo(Endo&&) = delete;
    Endo& operator=(Endo const&) = delete;
    Endo& operator=(Endo&&) = delete;

    /// Presses keys.
    void type(std::string_view keys) const
    {
        REQUIRE(endo::platform::writeAll(_keyboard, keys) == endo::platform::WriteResult::Complete);
    }

    /// Sends SIGINT to endo alone, as `kill -INT` does.
    void interrupt() const
    {
        REQUIRE_FALSE(_hasEnded);
        REQUIRE(kill(_process, SIGINT) == 0);
    }

    /// Waits until a text is on the screen.
    void expect(std::string_view text)
    {
        while (!_screen.contains(text))
        {
            INFO("waiting for: " << text);
            REQUIRE(readMore());
        }
    }

    /// Waits until endo has ended.
    /// @return Its exit code, or the negative number of the signal that ended it.
    int exitCode()
    {
        while (readMore())
            ;
        auto status = 0;
        REQUIRE(waitpid(_process, &status, 0) == _process);
        _hasEnded = true;
        return WIFEXITED(status) ? WEXITSTATUS(status) : -WTERMSIG(status);
    }

    /// @return All that was on the screen so far.
    [[nodiscard]] std::string const& screen() const noexcept { return _screen; }

  private:
    /// Reads what endo writes next.
    /// @return Whether there was something; if not, nobody can write to the terminal any more.
    bool readMore()
    {
        INFO("on the screen: " << _screen);
        REQUIRE(endo::platform::waitForInput(_keyboard, Patience) != endo::platform::InputState::Waiting);
        auto buffer = std::array<char, 1024> {};
        auto const count = read(_keyboard, buffer.data(), buffer.size());
        if (count <= 0) // Linux reports an error at the end.
            return false;
        _screen.append(buffer.data(), static_cast<std::size_t>(count));
        return true;
    }

    int _keyboard;
    pid_t _process = -1;
    bool _hasEnded = false;
    std::string _screen;
};

constexpr auto CtrlC = std::string_view { "\x03" };

/// Prints a text.
std::string printed(std::string_view text)
{
    return std::format(R"((callDirect (builtin "println") 1 @1:1-1:9 (typeArgs 0) (string "{}" 0 @1:1-1:9)))",
                       text);
}

/// `while true do ()`
constexpr auto Loop = std::string_view { "(while 1 @1:1-1:9 (bool true 8 @1:1-1:9) (unit 1 @1:1-1:9))" };

/// Runs a stage of a command and prints its result.
std::string command(std::string_view stage)
{
    return std::format(
        R"((callDirect (builtin "println") 1 @1:1-1:9 (typeArgs 4) (command print 4 @1:1-1:9 {})))", stage);
}

/// Runs the test program with two arguments, as a command.
std::string program(std::string_view action, std::string_view value)
{
    return command(std::format(
        R"((program @1:1-1:9 (string "{}" 0 @1:1-1:9) (string "{}" 0 @1:1-1:9) (string "{}" 0 @1:1-1:9)))",
        ENDO_TEST_PROGRAM,
        action,
        value));
}

/// `& sleep SECONDS`, a built-in command.
std::string sleep(int seconds)
{
    return command(std::format(R"((builtinCommand "sleep" @1:1-1:9 (string "{}" 0 @1:1-1:9)))", seconds));
}

/// The same program with `exec`.
std::string exec(std::string_view action, std::string_view value)
{
    return std::format(R"((callDirect (builtin "println") 1 @1:1-1:9 (typeArgs 4)
      (callDirect (builtin "exec") 4 @1:1-1:9 (typeArgs) (string "{}" 0 @1:1-1:9)
        (list 10 @1:1-1:9 (string "{}" 0 @1:1-1:9) (string "{}" 0 @1:1-1:9)))))",
                       ENDO_TEST_PROGRAM,
                       action,
                       value);
}

/// Writes a program that runs a body with a cleanup:
///
///     let use r = { name = "resource" } // prints `closed` when it is closed
///     try
///         println "ready"
///         BODY
///         println "after"
///     finally
///         println "finally"
///         CLEANUP
/// @return Its path.
std::string write(core::testing::ScopedTempDir const& directory,
                  std::string_view body,
                  std::string_view cleanup = "(unit 1 @1:1-1:9)")
{
    auto const path = directory / "program.tree";
    REQUIRE(core::platform::NativeFileSystem::instance().writeFile(
        path,
        std::format(
            R"((tree 3 "test.endo" script
  (types
    (0 str)
    (1 unit)
    (2 i64)
    (3 (named "builtin" "Error"))
    (4 (result 1 3))
    (5 (var 0))
    (6 (fun 5 1))
    (7 (named "" "Res"))
    (8 bool)
    (9 (fun 7 1))
    (10 (list 0))
    (11 (fun 10 4))
    (12 (fun 0 11)))
  (uses
    (record "builtin" "Error" 0 (field "code" 2) (field "message" 0))
    (builtin "exec" (type 12) (arity 2) (generics))
    (builtin "println" (type 6) (arity 1) (generics ()))
    (command "sleep"))
  (record "" "Res" 0 (closedBy (topLevel 0))
    (field "name" 0))
  (function 0 "close" (type 9) (arity 1) (generics) (params (0 "r" 7)) (captures) (notChecked)
    {})
  (value 1 "resource" (type 7) (generics))
  (main (notChecked) (cleanup (1 (topLevel 0)))
    (initTopLevel 1 1 @1:1-1:9
      (record ("name") 7 @1:1-1:9 (string "resource" 0 @1:1-1:9)))
    (tryFinally 1 @1:1-1:9
      (block 1 @1:1-1:9 (cleanup) {} {} {})
      (block 1 @1:1-1:9 (cleanup) {} {}))))
)",
            R"((callDirect (builtin "println") 1 @1:1-1:9 tail (typeArgs 0) (string "closed" 0 @1:1-1:9)))",
            printed("ready"),
            body,
            printed("after"),
            printed("finally"),
            cleanup)));
    return path.string();
}

/// Waits a little, so that what the program does after `ready` has begun. If it has not, the press ends the
/// program all the same.
void letItBegin()
{
    std::this_thread::sleep_for(500ms);
}

} // namespace

TEST_CASE("engine.CtrlC.cleans_up")
{
    struct Row
    {
        std::string_view name;
        std::string body;
        std::string_view begun = "ready"; ///< What is on the screen once it has begun.
        bool alsoAsSignal = true;         ///< Whether a signal to endo alone does the same.
    };

    auto const directory = core::testing::ScopedTempDir { "endo_ctrl_c" };
    for (auto const& [name, body, begun, alsoAsSignal]: {
             Row { .name = "loop", .body = std::string { Loop } },
             Row { .name = "built-in command", .body = sleep(30) },
             // If only endo gets the signal, the program goes on, and endo waits for it.
             Row { .name = "external program",
                   .body = program("ready-wait", "30000"),
                   .begun = "ready\r\nready",
                   .alsoAsSignal = false },
             Row { .name = "exec",
                   .body = exec("ready-wait", "30000"),
                   .begun = "ready\r\nready",
                   .alsoAsSignal = false },
         })
    {
        auto const path = write(directory, body);
        for (auto const asSignal: { false, true })
        {
            if (asSignal && !alsoAsSignal)
                continue;
            CAPTURE(name, asSignal);
            auto endo = Endo { { path } };
            endo.expect(begun);
            letItBegin();
            auto const pressed = std::chrono::steady_clock::now();
            if (asSignal)
                endo.interrupt();
            else
                endo.type(CtrlC);
            CHECK(endo.exitCode() == 130);
            CAPTURE(endo.screen());
            CHECK(endo.screen().ends_with("finally\r\nclosed\r\n"));
            CHECK_FALSE(endo.screen().contains("after"));
            CHECK(std::chrono::steady_clock::now() - pressed < 25s);
        }
    }
}

TEST_CASE("engine.CtrlC.during_cleanup")
{
    auto const directory = core::testing::ScopedTempDir { "endo_ctrl_c" };
    constexpr auto Warning = std::string_view { "Press Ctrl-C again to stop without cleaning up." };
    {
        // The second press only warns.
        auto endo = Endo { { write(directory, Loop, sleep(3)) } };
        endo.expect("ready");
        endo.type(CtrlC);
        endo.expect("finally");
        letItBegin();
        endo.type(CtrlC);
        endo.expect(Warning);
        CHECK(endo.exitCode() == 130);
        CHECK(endo.screen().ends_with("closed\r\n"));
    }
    {
        // The third one ends a cleanup that does not end by itself.
        auto endo = Endo { { write(directory, Loop, Loop) } };
        endo.expect("ready");
        endo.type(CtrlC);
        endo.expect("finally");
        endo.type(CtrlC);
        endo.expect(Warning);
        endo.type(CtrlC);
        CHECK(endo.exitCode() == EXIT_FAILURE);
        CHECK(endo.screen().contains("the cleanup was abandoned after Ctrl-C"));
        CHECK_FALSE(endo.screen().contains("closed"));
    }
}

TEST_CASE("engine.CtrlC.belongs_to_a_program_that_handles_it")
{
    auto const directory = core::testing::ScopedTempDir { "endo_ctrl_c" };
    auto const file = directory / "ready";
    for (auto const& body: { program("interrupts", file.string()), exec("interrupts", file.string()) })
    {
        CAPTURE(body);
        std::filesystem::remove(file);
        auto endo = Endo { { write(directory, body) } };
        auto const deadline = std::chrono::steady_clock::now() + Patience;
        while (!std::filesystem::exists(file) && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(10ms);
        // Pressed any earlier, it would end the command.
        REQUIRE(std::filesystem::exists(file));
        endo.type(CtrlC);
        std::this_thread::sleep_for(300ms);
        endo.type(CtrlC);
        CHECK(endo.exitCode() == EXIT_SUCCESS);
        CAPTURE(endo.screen());
        CHECK(endo.screen().ends_with("two\r\nOk ()\r\nafter\r\nfinally\r\nclosed\r\n"));
    }
}

TEST_CASE("engine.CtrlC.stays_ignored")
{
    auto const directory = core::testing::ScopedTempDir { "endo_ctrl_c" };
    auto endo = Endo { { write(directory, sleep(2)) }, AtStart::Ignored };
    endo.expect("ready");
    letItBegin();
    endo.interrupt();
    CHECK(endo.exitCode() == EXIT_SUCCESS);
    CHECK(endo.screen().ends_with("after\r\nfinally\r\nclosed\r\n"));
}

TEST_CASE("engine.CtrlC.source_file")
{
    auto const directory = core::testing::ScopedTempDir { "endo_ctrl_c" };
    auto const path = directory / "program.endo";
    for (auto const& body:
         { std::string { "while true do ()" },
           std::format(R"(println (exec "{}" ["ready-wait"; "30000"]))", ENDO_TEST_PROGRAM) })
    {
        CAPTURE(body);
        auto const source = std::format("uses console, process, diverge\n"
                                        "try\n"
                                        "    println \"ready\"\n"
                                        "    {}\n"
                                        "    println \"after\"\n"
                                        "finally\n"
                                        "    println \"finally\"\n",
                                        body);
        REQUIRE(core::platform::NativeFileSystem::instance().writeFile(path, source));
        auto endo = Endo { { path.string() } };
        endo.expect("ready");
        letItBegin();
        endo.type(CtrlC);
        CHECK(endo.exitCode() == 130);
        CAPTURE(endo.screen());
        CHECK(endo.screen().ends_with("finally\r\n"));
        CHECK_FALSE(endo.screen().contains("after"));
    }
}

TEST_CASE("engine.CtrlC.webassembly_program")
{
    // A module that never ends: (module (func (export "_start") (loop (br 0))))
    constexpr auto Endless = std::string_view { "\0asm\1\0\0\0"
                                                "\1\4\1\x60\0\0"
                                                "\3\2\1\0"
                                                "\7\n\1\6_start\0\0"
                                                "\n\t\1\7\0\3\x40\f\0\v\v",
                                                41 };
    auto const directory = core::testing::ScopedTempDir { "endo_ctrl_c" };
    auto const program = directory / "endless.wasm";
    auto& files = core::platform::NativeFileSystem::instance();
    REQUIRE(files.writeFile(program, Endless));
    REQUIRE(files.setPermissions(program, std::filesystem::perms { 0755 }));
    auto const body =
        command(std::format(R"((program @1:1-1:9 (string "{}" 0 @1:1-1:9)))", program.string()));
    auto endo = Endo { { write(directory, body) } };
    endo.expect("ready");
    letItBegin();
    endo.type(CtrlC);
    CHECK(endo.exitCode() == 130);
    CAPTURE(endo.screen());
    CHECK(endo.screen().ends_with("finally\r\nclosed\r\n"));
    CHECK_FALSE(endo.screen().contains("after"));
}
