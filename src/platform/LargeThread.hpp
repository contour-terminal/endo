// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <functional>
#include <memory>

#if defined(_WIN32)
    #include <thread>
#else
    #include <pthread.h>
#endif

namespace endo::platform
{

/// A thread with a stack as large as that of a main thread usually is. Others can be much smaller: 128 KiB
/// with musl, and 512 KiB on macOS. Programs that recurse would then end on them although they run on the
/// main thread.
class LargeThread
{
  public:
    /// Starts a thread. Throws std::system_error if the system has none.
    /// @param run What it does; must not throw.
    explicit LargeThread(std::function<void()> run);

    LargeThread(LargeThread const&) = delete;
    LargeThread& operator=(LargeThread const&) = delete;
    LargeThread(LargeThread&&) = delete;
    LargeThread& operator=(LargeThread&&) = delete;

    /// Waits for its end.
    ~LargeThread();

  private:
#if defined(_WIN32)
    std::thread _thread; ///< Has the stack that the linker has set for all threads of endo.
#else
    std::unique_ptr<std::function<void()>> _run; ///< Stays where it is.
    pthread_t _thread {};
#endif
};

} // namespace endo::platform
