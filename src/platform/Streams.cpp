// SPDX-License-Identifier: Apache-2.0
#include <platform/Streams.hpp>

namespace endo::platform
{

std::size_t readAvailable(core::platform::NativeHandle input, std::span<char> bytes)
{
    if (waitForInput(input, std::chrono::milliseconds { 0 }) != InputState::Ready)
        return 0;
    auto const count = core::platform::platformRead(input, bytes.data(), bytes.size());
    return count > 0 ? static_cast<std::size_t>(count) : 0;
}

} // namespace endo::platform
