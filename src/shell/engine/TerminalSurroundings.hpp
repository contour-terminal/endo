// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/platform/ProcessEnvironment.hpp>
#include <core/platform/WorkingDirectory.hpp>

#include <string>
#include <vector>

#include <program/System.hpp>

namespace endo
{
class SixelCapabilityProvider;
class TTY;
} // namespace endo

namespace endo::engine
{

/// @param tty The terminal.
/// @param sixel Knows whether it shows pictures; must outlive the program.
/// @param variables The environment variables; must outlive the program.
/// @param directory The working directory; must outlive the program.
/// @param arguments What the program was started with.
/// @return The surroundings of a program that has the terminal of endo.
[[nodiscard]] program::System::Surroundings surroundingsOf(TTY& tty,
                                                           SixelCapabilityProvider& sixel,
                                                           core::platform::ProcessEnvironment& variables,
                                                           core::platform::WorkingDirectory& directory,
                                                           std::vector<std::string> arguments);

} // namespace endo::engine
