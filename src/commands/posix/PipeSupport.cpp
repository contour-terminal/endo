// SPDX-License-Identifier: Apache-2.0
#include <csignal>

#include <commands/PipeSupport.hpp>

namespace endo::commands
{

ClosedPipeRule nativeClosedPipeRule() noexcept
{
    return ClosedPipeRule::Signal;
}

void ignoreClosedPipes() noexcept
{
    std::signal(SIGPIPE, SIG_IGN);
}

void wakeThread(std::thread& /*thread*/)
{
}

} // namespace endo::commands
