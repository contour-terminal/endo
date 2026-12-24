// SPDX-License-Identifier: Apache-2.0
#if !defined(_WIN32)

    #include <catch2/catch_test_macros.hpp>

    #include <array>
    #include <chrono>
    #include <csignal>
    #include <cstdlib>
    #include <string_view>

    #include <sys/ioctl.h>
    #include <sys/wait.h>

    #include <fcntl.h>
    #include <unistd.h>

    #include <platform/Pipe.hpp>
    #include <platform/Streams.hpp>

using namespace std::chrono_literals;
using endo::platform::InputState;

namespace
{

/// Runs a function in a child process.
/// @param run Returns the exit code of the child.
/// @return That code, or -1 if the child ended in another way.
template <typename Run>
int inChild(Run const& run)
{
    auto const child = fork();
    if (child == 0)
        _exit(run());
    auto status = 0;
    return child > 0 && waitpid(child, &status, 0) == child && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

} // namespace

TEST_CASE("Streams.waitForInput.in_the_background", "[platform]")
{
    auto const keyboard = posix_openpt(O_RDWR | O_NOCTTY);
    REQUIRE(keyboard >= 0);
    REQUIRE(grantpt(keyboard) == 0);
    REQUIRE(unlockpt(keyboard) == 0);
    auto const terminal = open(ptsname(keyboard), O_RDWR | O_NOCTTY);
    REQUIRE(terminal >= 0);
    auto const stateOf = [](int input) {
        return static_cast<int>(endo::platform::waitForInput(input, 0ms));
    };

    // Nobody has typed anything. It is no terminal of this session, so there are no jobs here.
    CHECK(stateOf(terminal) == static_cast<int>(InputState::Waiting));
    CHECK(stateOf(keyboard) == static_cast<int>(InputState::Waiting));
    CHECK(inChild([&] {
              setsid();
              if (ioctl(terminal, TIOCSCTTY, 0) != 0)
                  return EXIT_FAILURE + 100;
              // This one owns the terminal, and a group of its own does not.
              if (stateOf(terminal) != static_cast<int>(InputState::Waiting))
                  return EXIT_FAILURE + 101;
              return inChild([&] {
                  setpgid(0, 0);
                  return stateOf(terminal);
              });
          })
          == static_cast<int>(InputState::Ready));
    close(terminal);
    close(keyboard);
}

TEST_CASE("Streams.readAvailable.never_waits", "[platform]")
{
    auto const pipe = endo::platform::createPipe();
    REQUIRE(pipe.has_value());
    auto const input = (*pipe)->reader();
    auto bytes = std::array<char, 3> {};
    CHECK(endo::platform::readAvailable(input, bytes) == 0);

    REQUIRE(endo::platform::writeAll((*pipe)->writer(), "abcd") == endo::platform::WriteResult::Complete);
    CHECK(endo::platform::readAvailable(input, bytes) == 3);
    CHECK(std::string_view { bytes.data(), 3 } == "abc");
    CHECK(endo::platform::readAvailable(input, bytes) == 1);
    CHECK(bytes.front() == 'd');
    CHECK(endo::platform::readAvailable(input, bytes) == 0);

    (*pipe)->closeWriter();
    CHECK(endo::platform::readAvailable(input, bytes) == 0);
}

TEST_CASE("Streams.writeAllUnsignalled.survives_a_closed_pipe", "[platform]")
{
    // With the default action, the signal would end the process.
    auto* const before = std::signal(SIGPIPE, SIG_DFL);
    auto const pipe = endo::platform::createPipe();
    REQUIRE(pipe.has_value());
    CHECK(endo::platform::writeAllUnsignalled((*pipe)->writer(), "a")
          == endo::platform::WriteResult::Complete);
    (*pipe)->closeReader();
    CHECK(endo::platform::writeAllUnsignalled((*pipe)->writer(), "b") == endo::platform::WriteResult::Closed);
    // Nor does it come later.
    CHECK(endo::platform::writeAllUnsignalled((*pipe)->writer(), "c") == endo::platform::WriteResult::Closed);
    std::signal(SIGPIPE, before);
}

#endif
