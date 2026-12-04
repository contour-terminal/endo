// SPDX-License-Identifier: Apache-2.0
#pragma once

#if !defined(_WIN32)

    #include <unistd.h>
    #if defined(__APPLE__)
        #include <crt_externs.h>
    #endif

namespace endo::platform
{

/// @return This process's environment block (`NAME=value` strings, null-terminated array).
[[nodiscard]] inline char** processEnvironmentBlock() noexcept
{
    #if defined(__APPLE__)
    // macOS's headers declare no `environ`; this is the documented way to reach it.
    return *_NSGetEnviron();
    #else
    return environ; // <unistd.h>
    #endif
}

/// Replaces this process's environment block, e.g. in a forked child right before `exec`.
/// @param block Null-terminated array of `NAME=value` strings; must outlive the process image.
inline void setProcessEnvironmentBlock(char** block) noexcept
{
    #if defined(__APPLE__)
    *_NSGetEnviron() = block;
    #else
    environ = block;
    #endif
}

} // namespace endo::platform

#endif
