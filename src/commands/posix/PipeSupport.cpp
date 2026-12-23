// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cerrno>
#include <climits>
#include <csignal>
#include <cstddef>

#include <sys/stat.h>

#include <poll.h>
#include <unistd.h>

#include <commands/PipeSupport.hpp>

namespace endo::commands
{

namespace
{
    /// How often a full pipe asks whether to give up, in milliseconds.
    constexpr auto StopInterval = 50;

    /// The most bytes to write into a file at once.
    constexpr auto BlockSize = std::size_t { 64 } * 1024;
} // namespace

ClosedPipeRule nativeClosedPipeRule() noexcept
{
    return ClosedPipeRule::Signal;
}

struct ClosedPipeGuard::Previous
{
    struct sigaction action {}; ///< What was set for `SIGPIPE`.
};

ClosedPipeGuard::ClosedPipeGuard(): _previous { std::make_unique<Previous>() }
{
    struct sigaction ignore {};
    ignore.sa_handler = SIG_IGN;
    sigemptyset(&ignore.sa_mask);
    sigaction(SIGPIPE, &ignore, &_previous->action);
}

ClosedPipeGuard::~ClosedPipeGuard()
{
    sigaction(SIGPIPE, &_previous->action, nullptr);
}

std::optional<platform::WriteResult> writeUnlessStopped(core::platform::NativeHandle output,
                                                        std::string_view text,
                                                        std::function<bool()> const& stop)
{
    struct stat status {};
    auto const isFile = ::fstat(output, &status) == 0 && S_ISREG(status.st_mode);
    while (!text.empty())
    {
        if (stop())
            return std::nullopt;
        if (!isFile)
        {
            // Anything but silence is worth a try: macOS cannot wait for some devices, and says so here.
            auto entry = pollfd { .fd = output, .events = POLLOUT, .revents = 0 };
            if (::poll(&entry, 1, StopInterval) <= 0)
                continue;
        }
        // A pipe that is ready takes this many bytes without waiting.
        auto const size = std::min<std::size_t>(text.size(), isFile ? BlockSize : PIPE_BUF);
        auto const written = ::write(output, text.data(), size);
        if (written >= 0)
            text.remove_prefix(static_cast<std::size_t>(written));
        else if (errno == EPIPE)
            return platform::WriteResult::Closed;
        else if (errno != EINTR && errno != EAGAIN)
            return platform::WriteResult::Failed;
    }
    return platform::WriteResult::Complete;
}

void wakeThread(std::thread& /*thread*/)
{
}

} // namespace endo::commands
