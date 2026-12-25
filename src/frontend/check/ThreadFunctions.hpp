// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

/// @file
/// What is known about the functions of the library that run others on other threads. Each one has the mark
/// `crosses` in Natives.endoi.

namespace endo::frontend
{

/// What happens to a value that goes to another thread.
enum class Crossing : uint8_t
{
    Copied,     ///< Both have it afterwards, so it cannot have an owner.
    HandedOver, ///< Only the other thread has it.
    Lent, ///< The other thread looks at it, while whoever has it waits. Everything but a buffer is copied.
};

/// One of these functions.
struct ThreadFunctionInfo
{
    std::string_view name;  ///< Its name in the catalogue.
    std::size_t first = 0;  ///< The first argument that is a function for other threads.
    std::size_t count = 1;  ///< How many of those there are, one behind the other.
    Crossing crossing = {}; ///< What happens to the values that they get.

    /// @return Whether an argument is a function that runs on another thread.
    [[nodiscard]] constexpr bool runsArgument(std::size_t index) const noexcept
    {
        return index >= first && index < first + count;
    }
};

/// All of them.
inline constexpr auto ThreadFunctionInfos = std::to_array<ThreadFunctionInfo>({
    { .name = "Thread.both", .count = 2 },
    { .name = "Thread.each" },
    { .name = "Thread.map" },
    { .name = "Thread.serve", .first = 2, .crossing = Crossing::HandedOver },
});

/// @param name The name of a function in the catalogue.
/// @return What is known about it, or null if it runs nothing on other threads.
[[nodiscard]] constexpr ThreadFunctionInfo const* findThreadFunction(std::string_view name) noexcept
{
    for (auto const& info: ThreadFunctionInfos)
        if (info.name == name)
            return &info;
    return nullptr;
}

} // namespace endo::frontend
