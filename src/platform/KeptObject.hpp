// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <memory>
#include <utility>

namespace endo::platform
{

/// Makes an object that is never destroyed, for one that the whole process shares.
///
/// Threads that nobody waits for, such as the one that asks git for the prompt, can still run while the
/// process ends. By then an ordinary static object is gone, and on macOS a lock on such a mutex aborts. The
/// system takes the memory back.
/// @tparam T Its type. It must need no destruction, such as to write something.
/// @param arguments What its constructor gets.
/// @return The object; to be kept in a `static` reference.
template <typename T, typename... Arguments>
[[nodiscard]] T& makeKept(Arguments&&... arguments)
{
    return *std::make_unique<T>(std::forward<Arguments>(arguments)...).release();
}

} // namespace endo::platform
