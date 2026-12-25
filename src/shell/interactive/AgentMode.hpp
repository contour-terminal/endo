// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file AgentMode.hpp
/// What the prompt knows of an agent.

namespace endo::interactive
{

/// An agent that the user can talk to in place of the shell.
class AgentMode
{
  public:
    AgentMode() = default;
    AgentMode(AgentMode const&) = delete;
    AgentMode(AgentMode&&) = delete;
    AgentMode& operator=(AgentMode const&) = delete;
    AgentMode& operator=(AgentMode&&) = delete;
    virtual ~AgentMode() = default;

    /// Has the terminal, in the mode of the prompt, until the user goes back to the shell or the terminal is
    /// gone. A new prompt follows.
    virtual void run() = 0;
};

} // namespace endo::interactive
