// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <format>

#include <agent/GitCommand.hpp>
#include <agent/PermissionManager.hpp>
#include <agent/Types.hpp>

namespace endo::agent
{

PermissionManager::PermissionManager(PermissionConfig config): _config(std::move(config))
{
}

void PermissionManager::setPromptCallback(PermissionPromptCallback callback)
{
    _promptCallback = std::move(callback);
}

void PermissionManager::setConfig(PermissionConfig config)
{
    _config = std::move(config);
}

auto PermissionManager::config() const noexcept -> PermissionConfig const&
{
    return _config;
}

auto PermissionManager::checkPermission(std::string_view toolName,
                                        ToolRisk baseRisk,
                                        nlohmann::json const& arguments,
                                        std::string_view note) -> PermissionDecision
{
    // Blocked tools are always denied regardless of policy.
    if (baseRisk == ToolRisk::Blocked)
        return PermissionDecision::Blocked;

    // ReadOnly tools are always approved.
    if (baseRisk == ToolRisk::ReadOnly)
        return PermissionDecision::Approved;

    // TrustAll policy: approve everything.
    if (_config.policy == PermissionPolicy::TrustAll)
        return PermissionDecision::Approved;

    // ReadOnly policy: deny all non-ReadOnly tools.
    if (_config.policy == PermissionPolicy::ReadOnly)
        return PermissionDecision::Denied;

    // Who trusts a tool has not thought of a call that is Unknown or Destructive.
    if (baseRisk == ToolRisk::Mutating && isTrustedTool(toolName))
        return PermissionDecision::Approved;

    // TrustSession policy: auto-approve Mutating, still prompt Destructive.
    if (_config.policy == PermissionPolicy::TrustSession && baseRisk == ToolRisk::Mutating)
        return PermissionDecision::Approved;

    // Check session-level approvals.
    auto const toolNameStr = std::string(toolName);
    if (baseRisk == ToolRisk::Mutating && _approvedTools.contains(toolNameStr))
        return PermissionDecision::Approved;

    // Need to prompt. If no callback, fail safe to denied.
    if (!_promptCallback)
        return PermissionDecision::Denied;

    auto prompt = PermissionPrompt {
        .toolName = toolNameStr,
        .riskLevel = baseRisk,
        .description = buildDescription(toolName, arguments),
        .commandPreview = buildCommandPreview(toolName, arguments),
    };

    if (!note.empty())
        prompt.commandPreview = std::format(
            "{}\n({})", prompt.commandPreview.empty() ? prompt.description : prompt.commandPreview, note);

    auto const decision = _promptCallback(prompt);

    if (decision != PermissionDecision::ApprovedForSession)
        return decision;
    if (canApproveForSession(baseRisk))
        _approvedTools.insert(toolNameStr);
    return PermissionDecision::Approved;
}

void PermissionManager::resetApprovals()
{
    _approvedTools.clear();
}

auto PermissionManager::approvedTools() const -> std::set<std::string> const&
{
    return _approvedTools;
}

auto PermissionManager::buildCommandPreview(std::string_view toolName, nlohmann::json const& arguments)
    -> std::string
{
    if (!arguments.is_object())
        return {};

    if (toolName == "shell_execute")
        return arguments.value("command", std::string {});

    if (toolName == "git")
        return gitCommandLine(gitCall(arguments));

    if (toolName == "endo_execute")
        return arguments.value("source", std::string {});

    // The description names the file.
    if (toolName == "write_file" || toolName == "edit_file")
        return {};

    // Any other tool, such as one of an MCP server: only its arguments say what it would do.
    return dumpJson(arguments, 2);
}

auto PermissionManager::buildDescription(std::string_view toolName, nlohmann::json const& arguments)
    -> std::string
{
    if (!arguments.is_object())
        return std::format("Execute tool: {}", toolName);

    if (toolName == "write_file")
    {
        auto const path = arguments.value("path", std::string {});
        return std::format("Write to {}", path.empty() ? "(unknown file)" : path);
    }

    if (toolName == "edit_file")
    {
        auto const path = arguments.value("path", std::string {});
        return std::format("Edit {}", path.empty() ? "(unknown file)" : path);
    }

    if (toolName == "shell_execute")
    {
        auto const command = arguments.value("command", std::string {});
        if (command.size() > 80)
            return std::format("Execute: {}...", command.substr(0, 77));
        return std::format("Execute: {}", command);
    }

    if (toolName == "git")
    {
        auto const subcommand = arguments.value("subcommand", std::string {});
        return std::format("Run git {}", subcommand);
    }

    if (toolName == "save_memory")
        return "Save to agent memory";

    if (toolName == "endo_execute")
        return "Execute endo source code";

    return std::format("Execute tool: {}", toolName);
}

auto PermissionManager::isTrustedTool(std::string_view toolName) const -> bool
{
    return std::ranges::any_of(_config.trustedTools,
                               [toolName](auto const& trusted) { return trusted == toolName; });
}

} // namespace endo::agent
