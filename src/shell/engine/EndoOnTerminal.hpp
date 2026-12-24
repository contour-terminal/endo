// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include <sys/ioctl.h>
#include <sys/wait.h>

#include <fcntl.h>
#include <unistd.h>

#include <platform/Streams.hpp>

/// @file EndoOnTerminal.hpp
/// The program endo, for tests on POSIX. They have to define ENDO_PROGRAM as its path.

namespace endo::engine::testing
{

/// What SIGINT does when endo starts.
enum class AtStart : uint8_t
{
    Ends,    ///< As usual.
    Ignored, ///< Nothing, as sh wants it for `endo FILE &`.
};

/// How long something may take that has to happen. On a busy machine, a debug build needs 20 seconds to
/// start.
inline constexpr auto Patience = std::chrono::seconds { 120 };

/// The program endo on a terminal of its own, and the user in front of it.
class EndoOnTerminal
{
  public:
    /// @param arguments What to start it with.
    /// @param atStart What SIGINT does.
    /// @param prepare What the new process does before endo runs, such as to change its folder.
    explicit EndoOnTerminal(std::vector<std::string> const& arguments,
                            AtStart atStart = AtStart::Ends,
                            std::function<void()> const& prepare = {}):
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
            if (prepare)
                prepare();
            execv(pointers.front(), pointers.data());
            _exit(EXIT_FAILURE);
        }
        close(terminal);
        REQUIRE(_process > 0);
    }

    ~EndoOnTerminal()
    {
        if (!_hasEnded)
            kill(_process, SIGKILL);
        // First, since on macOS a process ends only once its terminal has shown all of its output.
        close(_keyboard);
        if (!_hasEnded)
            waitpid(_process, nullptr, 0);
    }

    EndoOnTerminal(EndoOnTerminal const&) = delete;
    EndoOnTerminal(EndoOnTerminal&&) = delete;
    EndoOnTerminal& operator=(EndoOnTerminal const&) = delete;
    EndoOnTerminal& operator=(EndoOnTerminal&&) = delete;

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

    /// Waits until a text without its colors is on the screen, behind the one of the last call.
    void expectText(std::string_view text)
    {
        auto shown = withoutSequences(_screen);
        while (shown.find(text, _seen) == std::string::npos)
        {
            INFO("waiting for: " << text << " in: " << shown);
            REQUIRE(readMore());
            shown = withoutSequences(_screen);
        }
        _seen = shown.find(text, _seen) + text.size();
    }

    /// Watches the screen for a while. A program whose output nobody reads stands still.
    /// @param time How long.
    void watch(std::chrono::milliseconds time)
    {
        auto const end = std::chrono::steady_clock::now() + time;
        while (true)
        {
            auto const left =
                std::chrono::duration_cast<std::chrono::milliseconds>(end - std::chrono::steady_clock::now());
            if (left.count() <= 0)
                return;
            if (endo::platform::waitForInput(_keyboard, left) != endo::platform::InputState::Waiting
                && !readMore())
                return;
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

    /// @param output What a program wrote to a terminal.
    /// @return Its text without control sequences. What a sequence jumps over is not in there.
    [[nodiscard]] static std::string withoutSequences(std::string_view output)
    {
        auto text = std::string {};
        while (!output.empty())
        {
            auto const start = output.find('\x1b');
            text += output.substr(0, start);
            if (start == std::string_view::npos || start + 1 == output.size())
                break;
            auto const kind = output[start + 1];
            output.remove_prefix(start + 2);
            auto end = std::size_t { 0 };
            if (kind == '[')
                end = output.find_first_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz@`{|}~");
            else if (kind == ']')
                end = output.find_first_of("\x07\\");
            else
                continue;
            output.remove_prefix(end == std::string_view::npos ? output.size() : end + 1);
        }
        return text;
    }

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
    std::size_t _seen = 0; ///< Where the text of the last expectText() ended.
};

} // namespace endo::engine::testing
