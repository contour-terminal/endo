// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <agent/tools/FileTool.hpp>

namespace endo::agent
{

/// Tool for file pattern matching using glob patterns.
///
/// Input: { pattern: string, path?: string }
/// - pattern: Glob pattern supporting *, **, and ? wildcards.
/// - path: Base directory to search in (default: current working directory).
///
/// Returns matching file paths sorted by modification time (newest first),
/// limited to 1000 results.
class GlobTool final: public FileTool
{
  public:
    /// @param project Where the agent works. Without it, every call is asked about.
    explicit GlobTool(std::optional<ProjectFolder> project = std::nullopt):
        FileTool { std::move(project), FileAccess::Reads }
    {
    }

    [[nodiscard]] auto name() const noexcept -> std::string_view override;
    [[nodiscard]] auto definition() const -> ToolDefinition override;
    [[nodiscard]] auto execute(nlohmann::json const& arguments)
        -> std::expected<ToolResult, ToolError> override;
};

} // namespace endo::agent
