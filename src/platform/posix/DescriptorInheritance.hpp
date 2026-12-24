// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <mutex>

#include <platform/KeptObject.hpp>

namespace endo::platform
{

/// The lock that keeps a pipe away from children it is not meant for.
///
/// Without `pipe2`, as on macOS, a pipe is close-on-exec only a moment after it was made. A child that
/// another thread starts in between would keep it open, and whoever waits for the end of the pipe would wait
/// for that child. So this is held while such a pipe is made, and while a child is started.
///
/// A fork whose child goes on without exec has to hold it, too: otherwise the child can get a copy that a
/// thread it does not have keeps locked for ever.
///
/// Process-wide, like the descriptors it guards; the counterpart of handleInheritanceMutex() on Windows.
/// @return The one lock. It is there until the process has ended, see makeKept().
[[nodiscard]] inline std::mutex& descriptorInheritanceMutex() noexcept
{
    static auto& mutex = makeKept<std::mutex>();
    return mutex;
}

} // namespace endo::platform
