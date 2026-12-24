// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cerrno>
#include <climits>
#include <csignal>

#include <sys/select.h>
#include <sys/stat.h>
#include <sys/time.h>

#include <poll.h>
#include <pthread.h>
#include <termios.h>
#include <unistd.h>

#include <platform/Streams.hpp>

namespace endo::platform
{

namespace
{
    /// How often a writer that waits asks whether it has to end.
    constexpr auto StopInterval = std::chrono::milliseconds { 100 };

    /// Waits with `select` for what `poll` cannot wait for: on macOS it calls terminals opened by name and
    /// devices such as /dev/null invalid.
    [[nodiscard]] InputState selectInput(int input, std::chrono::milliseconds timeout)
    {
        // `select` cannot take such a number. Reading then waits, or says what is wrong.
        if (input < 0 || input >= FD_SETSIZE)
            return InputState::Ready;
        auto readable = fd_set {};
        FD_ZERO(&readable);
        FD_SET(input, &readable);
        auto const seconds = std::chrono::duration_cast<std::chrono::seconds>(timeout);
        auto limit = timeval {};
        limit.tv_sec = static_cast<decltype(limit.tv_sec)>(seconds.count());
        limit.tv_usec =
            static_cast<decltype(limit.tv_usec)>(std::chrono::microseconds { timeout - seconds }.count());
        auto const ready = ::select(input + 1, &readable, nullptr, nullptr, &limit);
        return ready == 0 || (ready < 0 && errno == EINTR) ? InputState::Waiting : InputState::Ready;
    }

    /// Whether a read from @p input stops this process, or fails, since it is in a job in the background.
    /// @param input A terminal, or anything else, for which the answer is no.
    [[nodiscard]] bool isReadInBackground(int input)
    {
        auto const foreground = ::tcgetpgrp(input);
        // Only the terminal of the own session has this rule. Linux also answers for the terminal behind the
        // keyboard side of a pseudo-terminal, which belongs to another session.
        return foreground > 0 && foreground != ::getpgrp() && ::tcgetsid(input) == ::getsid(0);
    }

    /// @return How many bytes to write at once so that it does not block when `poll` says there is room.
    [[nodiscard]] std::size_t chunkFor(int output, std::size_t size)
    {
        if (size <= PIPE_BUF)
            return size;
        struct stat status {};
        auto const isFile = ::fstat(output, &status) == 0 && S_ISREG(status.st_mode);
        return isFile ? size : PIPE_BUF;
    }
} // namespace

InputState waitForInput(core::platform::NativeHandle input, std::chrono::milliseconds timeout)
{
    // `poll` leaves out negative numbers, and so would wait for ever.
    if (input < 0)
        return InputState::Failed;
    // Linux lets a job in the background wait here without end: only a read stops it, as the user expects.
    if (isReadInBackground(input))
        return InputState::Ready;
    auto entry = pollfd { .fd = input, .events = POLLIN, .revents = 0 };
    auto const ready = ::poll(&entry, 1, static_cast<int>(timeout.count()));
    if (ready < 0)
        return errno == EINTR ? InputState::Waiting : InputState::Failed;
    if ((entry.revents & POLLNVAL) != 0)
        return selectInput(input, timeout);
    if ((entry.revents & POLLERR) != 0)
        return InputState::Failed;
    return ready == 0 ? InputState::Waiting : InputState::Ready;
}

std::optional<std::uintmax_t> remainingSize(core::platform::NativeHandle input)
{
    struct stat status {};
    if (::fstat(input, &status) != 0 || !S_ISREG(status.st_mode))
        return std::nullopt;
    auto const position = ::lseek(input, 0, SEEK_CUR);
    if (position < 0)
        return std::nullopt;
    return static_cast<std::uintmax_t>(std::max<off_t>(status.st_size - position, 0));
}

bool unread(core::platform::NativeHandle input, std::size_t count)
{
    return ::lseek(input, -static_cast<off_t>(count), SEEK_CUR) >= 0;
}

WriteResult writeAll(core::platform::NativeHandle output,
                     std::string_view text,
                     std::function<bool()> const& stop)
{
    using Clock = std::chrono::steady_clock;

    // `poll` leaves out negative numbers, and so would wait for ever.
    if (output < 0)
        return WriteResult::Failed;
    auto const chunk = chunkFor(output, text.size());
    auto lastAsked = Clock::now();
    while (!text.empty())
    {
        // The handle may be shared, so it must not become non-blocking. Instead, write only as much as there
        // is room for. Only for pipes does POLLOUT promise that much room; writing to anything else, such as
        // a terminal, can still wait for a moment. Whatever else `poll` says, writing tells what is wrong.
        auto entry = pollfd { .fd = output, .events = POLLOUT, .revents = 0 };
        auto const ready = ::poll(&entry, 1, static_cast<int>(StopInterval.count()));
        auto const isWaiting = ready == 0 || (ready < 0 && errno == EINTR);
        // Ask also while there is room, since a long text can take a while.
        if (auto const now = Clock::now(); isWaiting || now - lastAsked >= StopInterval)
        {
            lastAsked = now;
            if (stop && stop())
                return WriteResult::Stopped;
        }
        if (isWaiting)
            continue;

        auto const written = core::platform::platformWrite(output, text.data(), std::min(chunk, text.size()));
        if (written >= 0)
            text.remove_prefix(static_cast<std::size_t>(written));
        // Another writer may have been faster if somebody made the handle non-blocking.
        else if (errno != EINTR && errno != EAGAIN)
            return errno == EPIPE ? WriteResult::Closed : WriteResult::Failed;
    }
    return WriteResult::Complete;
}

WriteResult writeAllUnsignalled(core::platform::NativeHandle output, std::string_view text)
{
    // The signal goes to the thread that writes. So this thread holds it back, and takes it away afterwards
    // if it was not there before.
    auto pipeSignal = sigset_t {};
    sigemptyset(&pipeSignal);
    sigaddset(&pipeSignal, SIGPIPE);
    auto before = sigset_t {};
    if (pthread_sigmask(SIG_BLOCK, &pipeSignal, &before) != 0)
        return WriteResult::Failed;
    auto const isPending = [] {
        auto pending = sigset_t {};
        return sigpending(&pending) == 0 && sigismember(&pending, SIGPIPE) == 1;
    };
    auto const wasPending = isPending();
    auto const result = writeAll(output, text);
    if (!wasPending && isPending())
    {
        auto signal = 0;
        sigwait(&pipeSignal, &signal);
    }
    pthread_sigmask(SIG_SETMASK, &before, nullptr);
    return result;
}

} // namespace endo::platform
