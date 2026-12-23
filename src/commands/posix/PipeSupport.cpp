// SPDX-License-Identifier: Apache-2.0
#include <csignal>

#include <commands/PipeSupport.hpp>

namespace endo::commands
{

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

void wakeThread(std::thread& /*thread*/)
{
}

} // namespace endo::commands
