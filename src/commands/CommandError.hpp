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
};

/// Says that something ended early because it was asked to, for example by Ctrl-C.
struct Stopped
{
};

} // namespace endo::commands
