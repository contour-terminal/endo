// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file Words.hpp
/// @brief The functions of the language that the words of a command turn into. `Command.quote` is quote() in
///        Patterns.hpp.

#include <core/Environment.hpp>

#include <string>
#include <string_view>

#include <platform/SystemInformation.hpp>

namespace endo::commands
{

/// `Command.home`: the home directory of a user.
/// @param user The user's name; empty for the current user.
/// @param environment Where the current user's directory is found.
/// @param system Knows the other users.
/// @return The directory. If there is none, `~` and the name, and so never an empty text.
[[nodiscard]] std::string home(std::string_view user,
                               core::Environment const& environment,
                               platform::SystemInformation const& system);

/// `Command.endLine`: ends the last line of a text.
/// @param text The text.
/// @return It with a line feed at its end, unless it is empty or has one there.
[[nodiscard]] std::string endLine(std::string_view text);

} // namespace endo::commands
