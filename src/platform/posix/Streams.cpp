// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cerrno>

#include <sys/stat.h>

#include <poll.h>
#include <unistd.h>

#include <platform/Streams.hpp>

namespace endo::platform
{

InputState waitForInput(core::platform::NativeHandle input, std::chrono::milliseconds timeout)
{
    auto entry = pollfd { .fd = input, .events = POLLIN, .revents = 0 };
    auto const ready = ::poll(&entry, 1, static_cast<int>(timeout.count()));
    if (ready < 0)
        return errno == EINTR ? InputState::Waiting : InputState::Failed;
    // macOS cannot wait for devices such as /dev/null and calls them invalid. If the handle really is,
    // reading says so.
    if ((entry.revents & POLLNVAL) != 0)
        return InputState::Ready;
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
