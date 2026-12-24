// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Environment.hpp>

#include <filesystem>
#include <string>
#include <vector>

/// @file AgentContext.hpp
/// What an agent knows about the place where it works.

namespace endo::agentmode
{

/// What an agent is told in front of a conversation, and what its prompt shows.
struct AgentContext
{
    std::string systemPrompt;           ///< For the agent that talks to the user.
    std::string exploreSystemPrompt;    ///< For the one that only looks around.
    std::string gitBranch;              ///< Empty outside of a repository.
    std::string projectPath;            ///< The folder, with `~` for the home.
    std::vector<std::string> filePaths; ///< The files of the project, for completion.
};

/// Reads the rules and the list of files of a project, and asks git for its branch. Can take a while.
/// @param folder The folder of the project.
/// @param environment Knows where git and the home are.
/// @return The context.
[[nodiscard]] AgentContext buildAgentContext(std::filesystem::path const& folder,
                                             core::Environment const& environment);

} // namespace endo::agentmode
