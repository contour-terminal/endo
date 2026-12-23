// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <thread>

#ifndef NOMINMAX
    #define NOMINMAX
#endif
#include <windows.h>

#include <commands/PipeSupport.hpp>

namespace endo::commands
{

namespace
{
    /// The most bytes to write at once. A pipe that does not wait takes a part of them, or none.
    constexpr auto BlockSize = std::size_t { 64 } * 1024;

    /// Between two looks at a full pipe, which Windows cannot wait for.
    constexpr auto Pause = std::chrono::milliseconds { 5 };
} // namespace

ClosedPipeRule nativeClosedPipeRule() noexcept
{
    return ClosedPipeRule::Order;
}

struct ClosedPipeGuard::Previous
{
};

ClosedPipeGuard::ClosedPipeGuard() = default;

ClosedPipeGuard::~ClosedPipeGuard() = default;

void feedPipe(core::platform::NativeHandle pipe, std::string_view text, std::function<bool()> const& stop)
{
    auto mode = DWORD { PIPE_READMODE_BYTE | PIPE_NOWAIT };
    if (SetNamedPipeHandleState(pipe, &mode, nullptr, nullptr) == 0)
        return;
    auto size = BlockSize;
    while (!text.empty())
    {
        auto written = DWORD { 0 };
        if (WriteFile(pipe, text.data(), static_cast<DWORD>(std::min(text.size(), size)), &written, nullptr)
            == 0)
            return;
        text.remove_prefix(written);
        if (written != 0)
        {
            size = BlockSize;
            continue;
        }
        // Some versions write nothing at all if not everything fits.
        if (size > 1)
        {
            size /= 2;
            continue;
        }
        if (stop())
            return;
        std::this_thread::sleep_for(Pause);
    }
}

} // namespace endo::commands
