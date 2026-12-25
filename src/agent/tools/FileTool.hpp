// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <utility>

#include <agent/ProjectFolder.hpp>
#include <agent/tools/AgentTool.hpp>

namespace endo::agent
{

/// What a tool does with the file or folder that it is given.
enum class FileAccess : uint8_t
{
    Reads,  ///< Reads it. Without a path, that is the working directory.
    Writes, ///< Changes or creates it.
};

/// A tool for one file or folder, whose path is the argument `path`. How risky a call is depends on where
/// that path leads.
class FileTool: public AgentTool
{
  public:
    /// Reading in the project needs no question, and changing files there can be allowed for the session, but
    /// not those that a program obeys by itself. Anything else is asked about each time.
    [[nodiscard]] auto classifyRisk(nlohmann::json const& arguments) const -> ToolRisk final
    {
        auto const place = _project ? _project->placeOf(pathOf(arguments)) : PathPlace::Outside;
        if (_access == FileAccess::Reads)
            return place == PathPlace::Outside ? ToolRisk::Unknown : ToolRisk::ReadOnly;
        return place == PathPlace::Inside ? ToolRisk::Mutating : ToolRisk::Unknown;
    }

    [[nodiscard]] auto noteForUser(nlohmann::json const& arguments) const -> std::string final
    {
        auto const path = pathOf(arguments);
        auto const target = _project ? _project->resolve(path) : std::nullopt;
        if (!target)
            return "it cannot be told where this path leads";
        return *target == std::filesystem::path { path }
                   ? std::string {}
                   : std::format("this path leads to {}", target->string());
    }

  protected:
    /// @param project Where the agent works. Without it, every call is asked about.
    /// @param access What the tool does.
    FileTool(std::optional<ProjectFolder> project, FileAccess access):
        _project { std::move(project) }, _access { access }
    {
    }

  private:
    /// @return The path, as the tools take it.
    [[nodiscard]] static auto pathOf(nlohmann::json const& arguments) -> std::string
    {
        auto path = arguments.value("path", std::string {});
        return path.empty() ? std::string { "." } : path;
    }

    std::optional<ProjectFolder> _project;
    FileAccess _access;
};

} // namespace endo::agent
