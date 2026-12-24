// SPDX-License-Identifier: Apache-2.0
#include <core/platform/UserPaths.hpp>

#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>

#include <agent/tools/SaveMemoryTool.hpp>

namespace endo::agent
{

SaveMemoryTool::SaveMemoryTool(MemorySavedCallback onSaved): _onSaved(std::move(onSaved))
{
}

auto SaveMemoryTool::name() const noexcept -> std::string_view
{
    return "save_memory";
}

auto SaveMemoryTool::definition() const -> ToolDefinition
{
    return ToolDefinition {
        .name = "save_memory",
        .description = "Saves a memory file to persistent agent memory (~/.config/endo/agent-memory/). "
                       "Memory files are loaded into the system prompt on every agent session, allowing "
                       "you to remember information across sessions. Use this to store learned project "
                       "patterns, user preferences, and key insights. The filename should not include "
                       "the .md extension.",
        .inputSchema =
            nlohmann::json {
                { "type", "object" },
                { "properties",
                  { { "filename",
                      { { "type", "string" },
                        { "description",
                          "The memory file name without extension (e.g. 'project-notes', "
                          "'preferences')" } } },
                    { "content",
                      { { "type", "string" }, { "description", "The markdown content to save" } } } } },
                { "required", nlohmann::json::array({ "filename", "content" }) },
            },
    };
}

auto SaveMemoryTool::memoryDirectory() -> std::filesystem::path
{
    if (auto const configDir = core::platform::configHome())
        return *configDir / "endo" / "agent-memory";
    return {};
}

auto SaveMemoryTool::execute(nlohmann::json const& arguments) -> std::expected<ToolResult, ToolError>
{
    auto const filename = arguments.value("filename", std::string {});
    if (filename.empty())
        return std::unexpected(ToolError { .message = "Missing required parameter: filename" });

    if (!arguments.contains("content"))
        return std::unexpected(ToolError { .message = "Missing required parameter: content" });

    // Reject filenames with path separators to prevent directory traversal.
    // A colon names a drive or a stream on Windows, and a null character ends the name.
    if (filename.find_first_of(std::string_view { "/\\:\0", 4 }) != std::string::npos)
        return std::unexpected(ToolError { .message = "Filename must not contain path separators" });

    auto const& content = arguments["content"].get_ref<std::string const&>();
    auto const memoryDir = memoryDirectory();
    if (memoryDir.empty())
        return std::unexpected(ToolError { .message = "Cannot determine home directory" });

    // Create memory directory if it does not exist.
    auto ec = std::error_code {};
    std::filesystem::create_directories(memoryDir, ec);
    if (ec)
        return std::unexpected(
            ToolError { .message = std::format("Failed to create memory directory: {}", ec.message()) });

    auto const filePath = memoryDir / std::format("{}.md", filename);
    // Through a link, it would write to another file.
    auto const status = std::filesystem::symlink_status(filePath, ec);
    if (std::filesystem::exists(status) && !std::filesystem::is_regular_file(status))
        return std::unexpected(
            ToolError { .message = std::format("This is no normal file: {}", filePath.string()) });

    auto file = std::ofstream(filePath, std::ios::binary);
    if (!file.is_open())
        return std::unexpected(
            ToolError { .message = std::format("Failed to open file for writing: {}", filePath.string()) });

    file.write(content.data(), static_cast<std::streamsize>(content.size()));
    if (!file.good())
        return std::unexpected(
            ToolError { .message = std::format("Failed to write to file: {}", filePath.string()) });

    // Notify caller (e.g. to invalidate cached project context).
    if (_onSaved)
        _onSaved();

    return ToolResult {
        .content = std::format("Saved {} bytes to {}", content.size(), filePath.string()),
        .isError = false,
    };
}

} // namespace endo::agent
