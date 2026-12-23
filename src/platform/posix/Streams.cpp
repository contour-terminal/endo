// SPDX-License-Identifier: Apache-2.0
#include <cerrno>

#include <poll.h>

#include <platform/Streams.hpp>

namespace endo::platform
{

InputState waitForInput(core::platform::NativeHandle input, std::chrono::milliseconds timeout)
{
    auto entry = pollfd { .fd = input, .events = POLLIN, .revents = 0 };
    auto const ready = ::poll(&entry, 1, static_cast<int>(timeout.count()));
    if (ready < 0)
        return errno == EINTR ? InputState::Waiting : InputState::Failed;
    if ((entry.revents & (POLLERR | POLLNVAL)) != 0)
        return InputState::Failed;
    return ready == 0 ? InputState::Waiting : InputState::Ready;
}

WriteResult writeAll(core::platform::NativeHandle output, std::string_view text)
{
    while (!text.empty())
    {
        auto const written = core::platform::platformWrite(output, text.data(), text.size());
        if (written >= 0)
        {
            text.remove_prefix(static_cast<std::size_t>(written));
            continue;
        }
        if (errno == EAGAIN)
        {
            // Whoever shares the output made it non-blocking.
            auto entry = pollfd { .fd = output, .events = POLLOUT, .revents = 0 };
            if (::poll(&entry, 1, -1) >= 0 || errno == EINTR)
                continue;
        }
        if (errno == EINTR)
            continue;
        return errno == EPIPE ? WriteResult::Closed : WriteResult::Failed;
    }
    return WriteResult::Complete;
}

} // namespace endo::platform
