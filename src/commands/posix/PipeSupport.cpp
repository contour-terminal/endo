// SPDX-License-Identifier: Apache-2.0
#include <cerrno>
#include <csignal>

#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

#include <commands/PipeSupport.hpp>

namespace endo::commands
{

namespace
{
    /// How often a full pipe asks whether to give up, in milliseconds.
    constexpr auto StopInterval = 50;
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

void feedPipe(core::platform::NativeHandle pipe, std::string_view text, std::function<bool()> const& stop)
{
    // Somebody who never reads must not hold up this process for ever.
    if (auto const flags = fcntl(pipe, F_GETFL); flags != -1)
        fcntl(pipe, F_SETFL, flags | O_NONBLOCK);
    while (!text.empty())
    {
        auto const written = ::write(pipe, text.data(), text.size());
        if (written >= 0)
        {
            text.remove_prefix(static_cast<std::size_t>(written));
            continue;
        }
        if (errno == EINTR)
            continue;
        if (errno != EAGAIN || stop())
            return;
        auto entry = pollfd { .fd = pipe, .events = POLLOUT, .revents = 0 };
        ::poll(&entry, 1, StopInterval);
    }
}

} // namespace endo::commands
