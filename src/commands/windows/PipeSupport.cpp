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

void wakeThread(std::thread& thread)
{
    // Fails if the thread is not waiting, which is fine.
    CancelSynchronousIo(thread.native_handle());
}

} // namespace endo::commands
