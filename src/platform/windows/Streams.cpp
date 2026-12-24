// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <limits>
#include <thread>

#include <windows.h>

#include <platform/Streams.hpp>

namespace endo::platform
{

namespace
{
    /// Waits for a pipe, which Windows cannot wait for: it has to be asked again and again.
    [[nodiscard]] InputState waitForPipe(HANDLE pipe, std::chrono::milliseconds timeout)
    {
        constexpr auto Pause = std::chrono::milliseconds { 5 };
        auto const deadline = std::chrono::steady_clock::now() + timeout;
        while (true)
        {
            auto available = DWORD { 0 };
            if (PeekNamedPipe(pipe, nullptr, 0, nullptr, &available, nullptr) == 0)
                // A read tells an ended pipe from a real error.
                return InputState::Ready;
            if (available > 0)
                return InputState::Ready;
            if (std::chrono::steady_clock::now() >= deadline)
                return InputState::Waiting;
            std::this_thread::sleep_for(Pause);
        }
    }
} // namespace

InputState waitForInput(core::platform::NativeHandle input, std::chrono::milliseconds timeout)
{
    switch (GetFileType(input))
    {
        case FILE_TYPE_PIPE: return waitForPipe(input, timeout);
        case FILE_TYPE_CHAR:
            // `NUL` is one as well, but only a console can be waited for.
            if (!core::platform::isTerminal(input))
                return InputState::Ready;
            switch (WaitForSingleObject(input, static_cast<DWORD>(timeout.count())))
            {
                case WAIT_OBJECT_0: return InputState::Ready;
                case WAIT_TIMEOUT: return InputState::Waiting;
                default: return InputState::Failed;
            }
        default: return InputState::Ready;
    }
}

std::optional<std::uintmax_t> remainingSize(core::platform::NativeHandle input)
{
    auto size = LARGE_INTEGER {};
    auto position = LARGE_INTEGER {};
    if (GetFileType(input) != FILE_TYPE_DISK || GetFileSizeEx(input, &size) == 0
        || SetFilePointerEx(input, LARGE_INTEGER {}, &position, FILE_CURRENT) == 0)
        return std::nullopt;
    return static_cast<std::uintmax_t>(std::max<LONGLONG>(size.QuadPart - position.QuadPart, 0));
}

bool unread(core::platform::NativeHandle input, std::size_t count)
{
    auto distance = LARGE_INTEGER {};
    distance.QuadPart = -static_cast<LONGLONG>(count);
    return SetFilePointerEx(input, distance, nullptr, FILE_CURRENT) != 0;
}

WriteResult writeAll(core::platform::NativeHandle output,
                     std::string_view text,
                     std::function<bool()> const& /*stop*/)
{
    while (!text.empty())
    {
        auto const size =
            static_cast<DWORD>(std::min<std::size_t>(text.size(), (std::numeric_limits<DWORD>::max)()));
        auto written = DWORD { 0 };
        if (WriteFile(output, text.data(), size, &written, nullptr) == 0)
        {
            auto const error = GetLastError();
            return error == ERROR_BROKEN_PIPE || error == ERROR_NO_DATA ? WriteResult::Closed
                                                                        : WriteResult::Failed;
        }
        // A success that wrote nothing would repeat for ever.
        if (written == 0)
            return WriteResult::Failed;
        text.remove_prefix(written);
    }
    return WriteResult::Complete;
}

WriteResult writeAllUnsignalled(core::platform::NativeHandle output, std::string_view text)
{
    // There is no such signal.
    return writeAll(output, text);
}

} // namespace endo::platform
