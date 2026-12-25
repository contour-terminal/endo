// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file CommandNames.hpp
/// What the name of a command means where a line runs.

#include <cstdint>
#include <functional>
#include <string_view>

namespace endo::agent
{

/// Whether the name of a command can be judged by what the command of that name usually does.
enum class NameMeaning : uint8_t
{
    Unknown, ///< Something else has the name, such as a function of the user, or nobody can tell.
    Command, ///< The program of the system or the built-in command that everybody knows by it.
};

/// Tells what a name without a path means in the session where a line would run. An empty function knows
/// nothing, so every name is Unknown.
using NameLookup = std::function<NameMeaning(std::string_view name)>;

/// @param lookup Tells what names mean; may be empty.
/// @param name The name of a command.
/// @return Whether it can be judged by its name.
[[nodiscard]] inline bool isUsualCommand(NameLookup const& lookup, std::string_view name)
{
    return lookup && lookup(name) == NameMeaning::Command;
}

} // namespace endo::agent
