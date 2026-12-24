// SPDX-License-Identifier: Apache-2.0
#include <string_view>
#include <system_error>
#include <tuple>

#include <dap/ProtocolStreams.hpp>
#include <platform/Streams.hpp>

#if defined(_WIN32)
    #include <cstdio>

    #include <io.h>
    #include <windows.h>
#else
    #include <array>
    #include <atomic>
    #include <cerrno>
    #include <csignal>

    #include <fcntl.h>
    #include <poll.h>
    #include <unistd.h>
#endif

namespace endo::dap
{

#if !defined(_WIN32)
namespace
{
    /// Where the handler of the signals writes. A handler cannot be given anything, so this is global.
    constinit std::atomic<int> farewellWriter = -1;

    void sayFarewell(int /*signal*/)
    {
        auto const before = errno;
        std::ignore = ::write(farewellWriter, "", 1);
        errno = before;
    }

    /// Has the signals that end a process write to a pipe instead, each one once. The pipe is never closed,
    /// since a signal can come at any time.
    /// @return Its reading end; nothing, with errno, if that fails.
    std::optional<int> catchFarewell()
    {
        auto ends = std::array<int, 2> {};
        if (::pipe(ends.data()) != 0)
            return std::nullopt;
        for (auto const end: ends)
            if (::fcntl(end, F_SETFD, FD_CLOEXEC) != 0)
                return std::nullopt;
        farewellWriter = ends[1];
        struct sigaction action {};
        action.sa_handler = sayFarewell;
        action.sa_flags = static_cast<int>(SA_RESETHAND) | SA_RESTART;
        for (auto const signal: { SIGTERM, SIGHUP, SIGINT })
        {
            // Whoever started this process may want it to outlive its terminal.
            struct sigaction present {};
            if (::sigaction(signal, nullptr, &present) == 0 && present.sa_handler != SIG_IGN)
                std::ignore = ::sigaction(signal, &action, nullptr);
        }
        return ends[0];
    }

    /// Waits until there is something to read from one of them.
    /// @return Whether it is from the first one only.
    bool isInputNext(int input, int farewell)
    {
        auto both = std::array { pollfd { .fd = farewell, .events = POLLIN, .revents = 0 },
                                 pollfd { .fd = input, .events = POLLIN, .revents = 0 } };
        while (::poll(both.data(), both.size(), -1) < 0)
            if (errno != EINTR)
                return true; // Reading says what is wrong.
        return both[0].revents == 0;
    }
} // namespace
#endif

HandleBuffer::~HandleBuffer()
{
    core::platform::platformClose(_handle);
}

HandleBuffer::int_type HandleBuffer::underflow()
{
#if !defined(_WIN32)
    if (_farewell && !isInputNext(_handle, *_farewell))
        return traits_type::eof();
#endif
    auto const count = core::platform::platformRead(_handle, _read.data(), _read.size());
    if (count <= 0)
        return traits_type::eof();
    setg(_read.data(), _read.data(), _read.data() + count);
    return traits_type::to_int_type(_read.front());
}

HandleBuffer::int_type HandleBuffer::overflow(int_type character)
{
    if (traits_type::eq_int_type(character, traits_type::eof()))
        return traits_type::not_eof(character);
    auto const text = traits_type::to_char_type(character);
    return xsputn(&text, 1) == 1 ? character : traits_type::eof();
}

std::streamsize HandleBuffer::xsputn(char const* text, std::streamsize size)
{
    auto const all = std::string_view { text, static_cast<std::size_t>(size) };
    return platform::writeAll(_handle, all) == platform::WriteResult::Complete ? size : 0;
}

#if defined(_WIN32)

std::expected<std::unique_ptr<ProtocolStreams>, std::string> ProtocolStreams::take()
{
    auto const failure = [] {
        return std::unexpected { std::system_category().message(static_cast<int>(GetLastError())) };
    };
    // No child inherits the copies.
    auto const copyOf = [](DWORD which) {
        auto copy = HANDLE { nullptr };
        auto const process = GetCurrentProcess();
        return DuplicateHandle(process, GetStdHandle(which), process, &copy, 0, FALSE, DUPLICATE_SAME_ACCESS)
                       != 0
                   ? copy
                   : nullptr;
    };
    auto* const input = copyOf(STD_INPUT_HANDLE);
    if (input == nullptr)
        return failure();
    auto* const output = copyOf(STD_OUTPUT_HANDLE);
    if (output == nullptr)
    {
        CloseHandle(input);
        return failure();
    }
    auto streams = std::make_unique<ProtocolStreams>(input, output);
    // The C library and the system each have an idea of their own of what the standard streams are; _dup2()
    // sets both.
    auto* nothing = static_cast<std::FILE*>(nullptr);
    if (fopen_s(&nothing, "NUL", "rb") != 0)
        return failure();
    auto const isSet =
        _dup2(_fileno(nothing), _fileno(stdin)) == 0 && _dup2(_fileno(stderr), _fileno(stdout)) == 0;
    std::fclose(nothing);
    if (!isSet)
        return failure();
    return streams;
}

#else

std::expected<std::unique_ptr<ProtocolStreams>, std::string> ProtocolStreams::take()
{
    auto const failure = [] {
        return std::unexpected { std::generic_category().message(errno) };
    };
    // No child inherits the copies. The first three numbers stay those of the standard streams, even if one
    // of them is closed.
    constexpr auto FirstOwn = 3;
    auto const input = ::fcntl(STDIN_FILENO, F_DUPFD_CLOEXEC, FirstOwn);
    if (input < 0)
        return failure();
    auto const output = ::fcntl(STDOUT_FILENO, F_DUPFD_CLOEXEC, FirstOwn);
    if (output < 0)
    {
        auto const reason = failure();
        ::close(input);
        return reason;
    }
    auto const farewell = catchFarewell();
    auto const signals = failure();
    auto streams = std::make_unique<ProtocolStreams>(input, output, farewell);
    if (!farewell)
        return signals;
    auto const nothing = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
    if (nothing < 0)
        return failure();
    auto const isSet = ::dup2(nothing, STDIN_FILENO) >= 0 && ::dup2(STDERR_FILENO, STDOUT_FILENO) >= 0;
    auto const reason = failure();
    ::close(nothing);
    if (!isSet)
        return reason;
    return streams;
}

#endif

} // namespace endo::dap
