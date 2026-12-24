// SPDX-License-Identifier: Apache-2.0
#include <shell/agent/AgentTools.hpp>

#include <memory>
#include <utility>

#include <agent/tools/EditFileTool.hpp>
#include <agent/tools/EndoExecuteTool.hpp>
#include <agent/tools/GitTool.hpp>
#include <agent/tools/GlobTool.hpp>
#include <agent/tools/GrepTool.hpp>
#include <agent/tools/ListDirectoryTool.hpp>
#include <agent/tools/ReadFileTool.hpp>
#include <agent/tools/SaveMemoryTool.hpp>
#include <agent/tools/SearchTool.hpp>
#include <agent/tools/SubmitPlanTool.hpp>
#include <agent/tools/WriteFileTool.hpp>

namespace endo::agentmode
{

AgentTools::AgentTools(Parts parts)
{
    auto const runSource = [run =
                                parts.runLine](std::string const& source, std::chrono::milliseconds timeout) {
        auto result = run(source, timeout);
        return agent::EndoExecResult { .output = std::move(result.output),
                                       .exitCode = result.exitCode,
                                       .timedOut = result.timedOut };
    };
    auto explore = std::make_unique<agent::ExploreTool>(
        parts.provider, parts.runLine, parts.meaningOf, parts.config.explore, std::move(parts.isCancelled));
    _explore = explore.get();

    _registry.registerTool(std::make_unique<agent::ReadFileTool>());
    _registry.registerTool(std::make_unique<agent::WriteFileTool>());
    _registry.registerTool(std::make_unique<agent::EditFileTool>());
    _registry.registerTool(std::make_unique<agent::GlobTool>());
    _registry.registerTool(std::make_unique<agent::GrepTool>());
    _registry.registerTool(std::make_unique<agent::SearchTool>());
    _registry.registerTool(std::make_unique<agent::ListDirectoryTool>());
    _registry.registerTool(std::make_unique<agent::ShellExecuteTool>(
        parts.runLine, parts.meaningOf, parts.config.permissions.blockedPatterns));
    _registry.registerTool(std::make_unique<agent::EndoExecuteTool>(runSource));
    _registry.registerTool(std::make_unique<agent::GitTool>(parts.runLine, parts.meaningOf));
    // The next conversation reads what was saved.
    _registry.registerTool(std::make_unique<agent::SaveMemoryTool>([] {}));
    _registry.registerTool(std::make_unique<agent::SubmitPlanTool>());
    _registry.registerTool(std::move(explore));
    _registry.registerTool(std::make_unique<agent::WebSearchTool>(parts.httpClient, _webSearch));
    _registry.registerTool(std::make_unique<agent::WebFetchTool>(parts.httpClient, _webFetch));
    _registry.registerTool(std::make_unique<agent::AskUserTool>(std::move(parts.askUser)));
}

} // namespace endo::agentmode
