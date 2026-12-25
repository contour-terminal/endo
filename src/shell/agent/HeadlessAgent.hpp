// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <shell/agent/AgentContext.hpp>

#include <functional>
#include <iosfwd>

#include <agent/AgentConfig.hpp>
#include <agent/HeadlessRunner.hpp>
#include <agent/RunCommand.hpp>
#include <agent/providers/LlmProvider.hpp>
#include <agent/tools/ShellExecuteTool.hpp>

/// @file HeadlessAgent.hpp
/// An agent that nobody watches.

namespace endo::http
{
class HttpClient;
}

namespace endo::agentmode
{

/// What a headless agent works with; all of it must outlive the run.
struct HeadlessParts
{
    agent::LlmProvider& provider;                ///< The model.
    http::HttpClient const& httpClient;          ///< For the tools of the web.
    agent::AgentConfig const& config;            ///< The settings of the user.
    AgentContext const& context;                 ///< About the project.
    agent::ShellExecuteCallback runLine;         ///< Runs a line of Endo.
    agent::CommandPlace place;                   ///< Where such a line runs, and the files of the tools are.
    std::function<bool()> isCancelled = nullptr; ///< Whether the user has ended the run.
    std::ostream& out;                           ///< Gets the answer, or the JSON.
    std::ostream& err;                           ///< Gets what was refused, and errors.
};

/// Runs one prompt until the model has answered.
///
/// Nobody can be asked. So what needs a question is refused, unless the user has allowed everything with
/// `--auto-approve`. What is blocked is refused also then.
/// @param options The prompt and how to run it.
/// @param parts What it works with.
/// @return What has happened.
agent::HeadlessRunResult runHeadlessAgent(agent::AgentRunOptions const& options, HeadlessParts const& parts);

} // namespace endo::agentmode
