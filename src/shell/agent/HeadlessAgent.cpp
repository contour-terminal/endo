// SPDX-License-Identifier: Apache-2.0
#include <shell/agent/AgentTools.hpp>
#include <shell/agent/HeadlessAgent.hpp>
#include <shell/agent/PlainText.hpp>

#include <chrono>
#include <format>
#include <ostream>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <agent/PermissionManager.hpp>
#include <agent/session/AgentSession.hpp>
#include <frontend/Diagnostic.hpp>

namespace endo::agentmode
{

namespace
{
    /// Tells the user what the agent was not allowed to do.
    void tellRefused(std::ostream& err, agent::PermissionPrompt const& prompt)
    {
        auto const& what = prompt.commandPreview.empty() ? prompt.description : prompt.commandPreview;
        err << std::format("endo agent run: refused without --auto-approve: {}: {}\n",
                           frontend::printable(prompt.toolName),
                           frontend::printableLines(what));
    }

    /// Ends the output for people.
    void tellEnd(HeadlessParts const& parts, agent::HeadlessRunResult const& result)
    {
        if (result.success && !result.response.empty() && !result.response.ends_with('\n'))
            parts.out << '\n';
        parts.out.flush();
        if (!result.success)
            parts.err << std::format("endo agent run: {}\n", frontend::printableLines(result.errorMessage));
        auto const& usage = result.tokenUsage;
        parts.err << std::format("[{}/{} | {} turns | in:{} out:{} cache_r:{} cache_w:{}]\n",
                                 result.providerName,
                                 result.modelName,
                                 result.turnCount,
                                 usage.inputTokens,
                                 usage.outputTokens,
                                 usage.cacheReadTokens,
                                 usage.cacheCreationTokens);
    }
} // namespace

agent::HeadlessRunResult runHeadlessAgent(agent::AgentRunOptions const& options, HeadlessParts const& parts)
{
    auto const model = parts.provider.modelInfo();
    auto result = agent::HeadlessRunResult {};
    result.providerName = model.providerName;
    result.modelName = model.modelName;

    auto tools = AgentTools { {
        .provider = parts.provider,
        .httpClient = parts.httpClient,
        .config = parts.config,
        .runLine = parts.runLine,
        .meaningOf = parts.meaningOf,
        .askUser =
            [](agent::UserQuestion const&) {
                return agent::UserAnswer { .answer = "Nobody can answer: this runs without a user.",
                                           .cancelled = true };
            },
        .isCancelled = parts.isCancelled,
    } };
    tools.setExplorePrompt(parts.context.exploreSystemPrompt);

    auto permissionConfig = parts.config.permissions;
    if (options.autoApprove)
        permissionConfig.policy = agent::PermissionPolicy::TrustAll;
    auto permissions = agent::PermissionManager { std::move(permissionConfig) };
    permissions.setPromptCallback([&](agent::PermissionPrompt const& prompt) {
        tellRefused(parts.err, prompt);
        return agent::PermissionDecision::Denied;
    });

    auto session = agent::AgentSession { parts.provider };
    session.setToolRegistry(&tools.registry());
    session.setPermissionManager(&permissions);
    session.setMaxToolResultSize(parts.config.maxToolResultSize);
    session.setMaxToolIterations(options.maxTurns);
    session.setSystemPrompt(parts.context.systemPrompt);
    session.setCancelCheck(parts.isCancelled);
    session.setToolResultCallback([&](std::string const& name,
                                      std::string const& content,
                                      bool isError,
                                      std::chrono::milliseconds duration) {
        result.toolCalls.push_back(
            { .name = name, .arguments = {}, .result = content, .isError = isError, .duration = duration });
    });
    // The result has no arguments. Each call reports itself before it runs, and its result behind that.
    auto arguments = std::vector<nlohmann::json> {};
    session.setToolStatusCallback([&](agent::ToolCall const& call) { arguments.push_back(call.arguments); });

    auto const show = [&](std::string_view token) {
        parts.out << withoutControls(token) << std::flush;
        return true;
    };
    auto answer = session.processMessage(
        options.prompt, options.jsonOutput ? agent::StreamCallback {} : agent::StreamCallback { show });
    for (auto&& [call, given]: std::views::zip(result.toolCalls, arguments))
        call.arguments = std::move(given);
    result.success = answer.has_value();
    if (answer)
        result.response = *std::move(answer);
    else
        result.errorMessage = answer.error().message;
    result.tokenUsage = session.sessionUsage();
    result.turnCount = session.turnCount();

    if (options.jsonOutput)
        parts.out << agent::toJson(result).dump(2, ' ', false, nlohmann::json::error_handler_t::replace)
                  << '\n';
    else
        tellEnd(parts, result);
    return result;
}

} // namespace endo::agentmode
