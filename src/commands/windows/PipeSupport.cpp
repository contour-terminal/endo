// SPDX-License-Identifier: Apache-2.0
#ifndef NOMINMAX
    #define NOMINMAX
#endif
#include <windows.h>

#include <commands/PipeSupport.hpp>

namespace endo::commands
{

ClosedPipeRule nativeClosedPipeRule() noexcept
{
    return ClosedPipeRule::Order;
}

struct ClosedPipeGuard::Previous
{
};

ClosedPipeGuard::ClosedPipeGuard() = default;

ClosedPipeGuard::~ClosedPipeGuard() = default;

std::optional<platform::WriteResult> writeUnlessStopped(core::platform::NativeHandle output,
                                                        std::string_view text,
                                                        std::function<bool()> const& stop)
{
    if (stop())
        return std::nullopt;
    auto const result = platform::writeAll(output, text);
    // wakeThread() makes it fail.
    if (result == platform::WriteResult::Failed && stop())
        return std::nullopt;
    return result;
}

void wakeThread(std::thread& thread)
{
    // Fails if the thread is not waiting, which is fine.
    CancelSynchronousIo(thread.native_handle());
}

} // namespace endo::commands
