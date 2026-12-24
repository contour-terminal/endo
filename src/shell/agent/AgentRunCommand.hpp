// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <span>

/// @file AgentRunCommand.hpp
/// `endo agent run`.

namespace endo::agentmode
{

/// Runs an agent on one prompt, with the settings of the user and the streams of this process.
/// @param args What stands behind `endo agent run`.
/// @return The exit code: 0 if the model has answered, 130 after Ctrl-C.
[[nodiscard]] int runAgentRunCommand(std::span<char const* const> args);

} // namespace endo::agentmode
