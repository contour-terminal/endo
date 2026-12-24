// SPDX-License-Identifier: Apache-2.0

/// @file TestProgram.cpp
/// @brief A program for the tests of pipelines, the same on every platform. Its first argument says what it
/// does;
///        if it is none of these, it writes its arguments, each in brackets.

#include <core/Environment.hpp>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <span>
#include <string>
#include <string_view>
#include <thread>

#if defined(_WIN32)
    #include <fcntl.h>
    #include <io.h>
#else
    #include <termios.h>
    #include <unistd.h>
#endif

namespace
{

/// How often Ctrl-C was pressed.
std::atomic<int> interrupts = 0;

/// The number that a text starts with.
int toNumber(std::string const& text)
{
    return static_cast<int>(std::strtol(text.c_str(), nullptr, 10));
}

} // namespace

int main(int argc, char const* argv[])
{
#if defined(_WIN32)
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stderr), _O_BINARY);
#endif
    auto const arguments = std::span { argv, static_cast<std::size_t>(argc) }.subspan(1);
    auto const action = std::string_view { arguments.empty() ? "" : arguments.front() };
    auto const value = std::string { arguments.size() > 1 ? arguments[1] : "" };

    if (action == "exit")
        return toNumber(value);
    if (action == "signal")
        return std::raise(toNumber(value));
    if (action == "variable")
    {
        std::cout << core::LiveEnvironment {}.get(value).value_or("(none)");
        return 0;
    }
    if (action == "wait" || action == "ready-wait")
    {
        if (action == "ready-wait")
            std::cout << "ready\n" << std::flush;
        if (arguments.size() > 2)
            std::ofstream { arguments[2] } << "ready\n"; // Says to a test that it runs.
        std::this_thread::sleep_for(std::chrono::milliseconds { toNumber(value) });
        std::cout << "done\n";
        return 0;
    }
    if (action == "until")
    {
        // until FILE [SECONDS]: waits until the file is there, so that a test need not guess a time.
        auto const limit = std::chrono::seconds { arguments.size() > 2 ? toNumber(arguments[2]) : 60 };
        auto const end = std::chrono::steady_clock::now() + limit;
        while (!std::filesystem::exists(value))
        {
            if (std::chrono::steady_clock::now() >= end)
            {
                std::cerr << "endo-test-program: '" << value << "' did not appear\n";
                return 1;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds { 5 });
        }
        // So that whoever should wait for this program, and does not, is through before it says "done".
        std::this_thread::sleep_for(std::chrono::milliseconds { 200 });
        std::cout << "done\n";
        return 0;
    }
    if (action == "interrupts")
    {
        // Says that it is ready by making a file, and that it has seen a Ctrl-C by another one, `FILE.first`:
        // two that come while it cannot run would be one. It ends with the second.
        std::signal(SIGINT, [](int) { ++interrupts; });
        std::ofstream { value } << "ready\n";
        while (interrupts < 1)
            std::this_thread::sleep_for(std::chrono::milliseconds { 5 });
        std::ofstream { value + ".first" } << "one\n";
        while (interrupts < 2)
            std::this_thread::sleep_for(std::chrono::milliseconds { 5 });
        std::cout << "two\n";
        return 0;
    }
#if !defined(_WIN32)
    if (action == "terminal")
    {
        std::cout << (tcgetpgrp(STDIN_FILENO) == getpgrp() ? "mine\n" : "not mine\n");
        return 0;
    }
    if (action == "silent")
    {
        // Changes the mode of the terminal, and ends without changing it back.
        auto settings = termios {};
        tcgetattr(STDIN_FILENO, &settings);
        settings.c_lflag &= ~tcflag_t { ECHO };
        tcsetattr(STDIN_FILENO, TCSANOW, &settings);
        return toNumber(value) == 0 ? 0 : std::raise(toNumber(value));
    }
    if (action == "suspend")
    {
        // Stops itself, but not its group.
        std::raise(SIGSTOP);
        std::cout << "continued\n";
        return 0;
    }
    if (action == "suspend-key")
    {
        std::cout << (std::signal(SIGTSTP, SIG_DFL) == SIG_IGN ? "ignored\n" : "stops\n");
        return 0;
    }
#endif
    if (action == "copy")
    {
        auto line = std::string {};
        while (std::getline(std::cin, line))
            std::cout << line << '\n';
        return 0;
    }
    if (action == "both")
    {
        std::cout << "output\n" << std::flush;
        std::cerr << "errors\n" << std::flush;
        return 0;
    }
    if (action == "endless")
    {
        // On Windows, writing fails once nobody reads; elsewhere a signal ends this.
        while (std::cout << "y\n")
            ;
        return 3;
    }
    for (auto const* const argument: arguments)
        std::cout << '[' << argument << ']';
    std::cout << '\n';
    return 0;
}
