// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <string>

namespace endo::commands
{

/// Why a command failed: the `Error` of the language.
struct CommandError
{
    int64_t code = 1;    ///< The exit code, or what stands for one.
    std::string message; ///< What to tell the user.
    /// Whether this is only the exit code of something that ran. That has normally said itself what is wrong.
    bool hasSpoken = false;

    /// Whether two are equal.
    [[nodiscard]] bool operator==(CommandError const&) const = default;
};

/// Says that something ended early because it was asked to, for example by Ctrl-C.
struct Stopped
{
    /// All are equal.
    [[nodiscard]] bool operator==(Stopped const&) const = default;
};

/// @param exitCode The exit code of a program or command.
/// @return It as the language shows it. On Windows it is a number without a sign, such as 3221225786
/// (0xC000013A).
[[nodiscard]] constexpr int64_t toErrorCode(int exitCode) noexcept
{
    return static_cast<uint32_t>(exitCode);
}

} // namespace endo::commands
