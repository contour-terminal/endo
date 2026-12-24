// SPDX-License-Identifier: Apache-2.0
#include <format>
#include <string>

#include <agent/GitCommand.hpp>
#include <agent/tools/GitTool.hpp>

namespace endo::agent
{

namespace
{
    constexpr auto MaxOutputSize = size_t { 30'000 };
    constexpr auto DefaultTimeout = std::chrono::milliseconds { 30'000 };
} // namespace

GitTool::GitTool(ShellExecuteCallback executeCallback, CommandPlace place):
    _executeCallback(std::move(executeCallback)), _place(std::move(place))
{
}

auto GitTool::name() const noexcept -> std::string_view
{
    return "git";
}

auto GitTool::definition() const -> ToolDefinition
{
    return ToolDefinition {
        .name = "git",
        .description = "Executes git operations. Read-only commands (status, diff, log, branch, show, "
                       "rev-parse, blame) are auto-approved. Dangerous patterns (push --force, "
                       "reset --hard, clean -f, branch -D) are blocked.",
        .inputSchema =
            nlohmann::json {
                { "type", "object" },
                { "properties",
                  { { "subcommand",
                      { { "type", "string" },
                        { "description", R"(The git subcommand (e.g. "status", "diff"))" } } },
                    { "args",
                      { { "type", "array" },
                        { "items", { { "type", "string" } } },
                        { "description", "Additional arguments for the subcommand" } } } } },
                { "required", nlohmann::json::array({ "subcommand" }) },
            },
    };
}

auto GitTool::execute(nlohmann::json const& arguments) -> std::expected<ToolResult, ToolError>
{
    auto const call = gitCall(arguments);
    if (call.subcommand.empty())
        return std::unexpected(ToolError { .message = "Missing required parameter: subcommand" });

    if (classifyGitCall(call, _place.project) == ToolRisk::Blocked)
    {
        return ToolResult {
            .content = std::format("Blocked: git {} is a destructive operation that is not allowed.",
                                   call.subcommand),
            .isError = true,
        };
    }

    if (!_executeCallback)
        return std::unexpected(ToolError { .message = "Shell execution callback not configured" });

    auto result = _executeCallback(gitCommandLine(call), DefaultTimeout);

    auto output = std::move(result.output);

    // Truncate output if too large
    if (output.size() > MaxOutputSize)
    {
        auto const truncatedBytes = output.size() - MaxOutputSize;
        output.resize(MaxOutputSize);
        output += std::format("\n\n[truncated — {} bytes omitted]", truncatedBytes);
    }

    if (result.timedOut)
    {
        return ToolResult {
            .content = std::format("Git command timed out\n{}", output),
            .isError = true,
        };
    }

    return ToolResult {
        .content = std::format("Exit code: {}\n{}", result.exitCode, output),
        .isError = result.exitCode != 0,
    };
}

auto GitTool::classifyRisk(nlohmann::json const& arguments) const -> ToolRisk
{
    auto const risk = classifyGitCall(gitCall(arguments), _place.project);
    return risk < ToolRisk::Unknown && !isUsualCommand(_place.meaningOf, "git") ? ToolRisk::Unknown : risk;
}

} // namespace endo::agent
