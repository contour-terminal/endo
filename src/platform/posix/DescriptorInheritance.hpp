// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <mutex>

namespace endo::platform
{

/// The lock that keeps a pipe away from children it is not meant for.
///
/// Without `pipe2`, as on macOS, a pipe is close-on-exec only a moment after it was made. A child that
/// another thread starts in between would keep it open, and whoever waits for the end of the pipe would wait
/// for that child. So this is held while such a pipe is made, and while a child is started.
///
/// Process-wide, like the descriptors it guards; the counterpart of handleInheritanceMutex() on Windows.
/// @return The one lock, for the life of the process.
[[nodiscard]] inline std::mutex& descriptorInheritanceMutex() noexcept
{
    static std::mutex mutex;
    return mutex;
}

} // namespace endo::platform
