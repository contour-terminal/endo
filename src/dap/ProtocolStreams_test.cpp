// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <dap/ProtocolStreams.hpp>

#if !defined(_WIN32)
    #include <array>
    #include <csignal>
    #include <cstdio>
    #include <cstdlib>
    #include <string>

    #include <sys/wait.h>

    #include <unistd.h>

using endo::dap::ProtocolStreams;

namespace
{

/// The two ends of a pipe.
struct Ends
{
    Ends() { REQUIRE(::pipe(numbers.data()) == 0); }

    [[nodiscard]] int reader() const { return numbers[0]; }

    [[nodiscard]] int writer() const { return numbers[1]; }

    std::array<int, 2> numbers {};
};

/// @return All that is written until the other side is closed.
std::string readAll(int reader)
{
    auto text = std::string {};
    auto buffer = std::array<char, 256> {};
    while (true)
    {
        auto const count = ::read(reader, buffer.data(), buffer.size());
        if (count <= 0)
            break;
        text.append(buffer.data(), static_cast<std::size_t>(count));
    }
    ::close(reader);
    return text;
}

} // namespace

TEST_CASE("ProtocolStreams.nobody_else_writes_there", "[dap]")
{
    auto const input = Ends {};
    auto const output = Ends {};
    auto const errors = Ends {};
    // In a process of its own, since it changes the standard streams.
    auto const child = ::fork();
    if (child == 0)
    {
        ::dup2(input.reader(), STDIN_FILENO);
        ::dup2(output.writer(), STDOUT_FILENO);
        ::dup2(errors.writer(), STDERR_FILENO);
        for (auto const& ends: { input, output, errors })
            for (auto const number: ends.numbers)
                ::close(number);
        auto const streams = ProtocolStreams::take();
        if (!streams)
            ::_exit(2);
        auto word = std::string {};
        (*streams)->input() >> word;
        (*streams)->output() << "answer to " << word << std::flush;
        ::write(STDOUT_FILENO, "stray ", 6);
        // Neither does a child, which reads nothing either.
        auto const code = std::system("cat; echo of a child");
        ::_exit(code == 0 ? 0 : 3);
    }
    REQUIRE(child > 0);
    ::close(input.reader());
    ::close(output.writer());
    ::close(errors.writer());
    REQUIRE(::write(input.writer(), "question more", 13) == 13);
    ::close(input.writer());
    CHECK(readAll(output.reader()) == "answer to question");
    CHECK(readAll(errors.reader()) == "stray of a child\n");
    auto status = 0;
    REQUIRE(::waitpid(child, &status, 0) == child);
    CHECK(status == 0);
}

TEST_CASE("ProtocolStreams.a_signal_ends_the_input", "[dap]")
{
    for (auto const signal: { SIGTERM, SIGHUP, SIGINT })
    {
        auto const input = Ends {};
        auto const output = Ends {};
        auto const child = ::fork();
        if (child == 0)
        {
            // Catch2 has handlers of its own.
            std::signal(signal, SIG_DFL);
            ::dup2(input.reader(), STDIN_FILENO);
            ::dup2(output.writer(), STDOUT_FILENO);
            auto const streams = ProtocolStreams::take();
            if (!streams)
                ::_exit(2);
            (*streams)->output() << "ready" << std::flush;
            // The other end of the input is still open.
            auto const isOver = (*streams)->input().get() == std::char_traits<char>::eof();
            ::_exit(isOver ? 0 : 3);
        }
        REQUIRE(child > 0);
        ::close(output.writer());
        auto ready = std::array<char, 5> {};
        REQUIRE(::read(output.reader(), ready.data(), ready.size()) == 5);
        REQUIRE(::kill(child, signal) == 0);
        auto status = 0;
        REQUIRE(::waitpid(child, &status, 0) == child);
        CHECK(status == 0);
        ::close(output.reader());
        ::close(input.reader());
        ::close(input.writer());
    }
}

TEST_CASE("ProtocolStreams.a_client_that_is_gone", "[dap]")
{
    auto const before = std::signal(SIGPIPE, SIG_IGN);
    auto const input = Ends {};
    auto const output = Ends {};
    ::close(input.writer());
    ::close(output.reader());
    {
        auto streams = ProtocolStreams { input.reader(), output.writer() };
        CHECK(streams.input().get() == std::char_traits<char>::eof());
        streams.output() << "nobody reads this" << std::flush;
        CHECK_FALSE(streams.output().good());
    }
    std::signal(SIGPIPE, before);
}

#endif
