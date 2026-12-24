// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <functional>
#include <string>

#include <agent/AgentConfig.hpp>
#include <agent/providers/LlmProvider.hpp>
#include <agent/tools/AskUserTool.hpp>
#include <agent/tools/ExploreTool.hpp>
#include <agent/tools/ShellExecuteTool.hpp>
#include <agent/tools/ToolRegistry.hpp>
#include <agent/tools/WebFetchTool.hpp>
#include <agent/tools/WebSearchTool.hpp>

/// @file AgentTools.hpp
/// What an agent can do in the shell.

namespace endo::http
{
class HttpClient;
}

namespace endo::agentmode
{

/// The tools of an agent, the same at the prompt and for `endo agent run`. They ask nobody: that is up to the
/// agent::PermissionManager of the session.
class AgentTools
{
  public:
    /// What they work with.
    struct Parts
    {
        agent::LlmProvider& provider;           ///< For the agent that explores. Must outlive the tools.
        http::HttpClient const& httpClient;     ///< For the web. Must outlive the tools.
        agent::AgentConfig const& config;       ///< Only read by the constructor.
        agent::ShellExecuteCallback runLine;    ///< Runs a line of Endo, see LineRunner.
        agent::CommandPlace place;              ///< Where such a line runs, and the files of the tools are.
        agent::AskUserCallback askUser;         ///< Asks the user what the agent wants to know.
        std::function<bool()> isCancelled = {}; ///< Whether the user has cancelled the turn.
    };

    /// @param parts What they work with.
    explicit AgentTools(Parts parts);
    AgentTools(AgentTools const&) = delete;
    AgentTools(AgentTools&&) = delete;
    AgentTools& operator=(AgentTools const&) = delete;
    AgentTools& operator=(AgentTools&&) = delete;
    ~AgentTools() = default;

    /// @return The tools, for agent::AgentSession.
    [[nodiscard]] agent::ToolRegistry& registry() noexcept { return _registry; }

    /// Not a parameter of the constructor, since the context of a project takes a while to be read.
    /// @param prompt What the agent that explores is told.
    void setExplorePrompt(std::string prompt) { _explore->setSystemPrompt(std::move(prompt)); }

  private:
    agent::WebSearchConfig _webSearch; ///< The tool refers to it.
    agent::WebFetchConfig _webFetch;   ///< The same.
    agent::ToolRegistry _registry;
    agent::ExploreTool* _explore = nullptr; ///< One of the registry; never null.
};

} // namespace endo::agentmode
