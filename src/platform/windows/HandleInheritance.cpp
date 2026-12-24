// SPDX-License-Identifier: Apache-2.0
#include <platform/KeptObject.hpp>
#include <platform/windows/HandleInheritance.hpp>

namespace endo::platform
{

std::mutex& handleInheritanceMutex() noexcept
{
    static auto& mutex = makeKept<std::mutex>();
    return mutex;
}

} // namespace endo::platform
