// SPDX-License-Identifier: Apache-2.0
#include <shell/agent/AgentContext.hpp>

#include <core/platform/PathUtils.hpp>
#include <core/platform/UserPaths.hpp>

#include <string_view>
#include <utility>

#include <agent/context/ProjectContextLoader.hpp>
#include <agent/context/SystemPromptBuilder.hpp>
#include <platform/CaptureOutput.hpp>

namespace endo::agentmode
{

namespace
{
    constexpr auto Instructions = std::string_view {
        "You are an AI assistant integrated into the endo shell. "
        "Help the user with shell commands, programming, system administration, and general questions. "
        "Be concise and direct. "
        "The tool shell_execute runs a line of the Endo shell. Endo is not POSIX sh: there are no "
        "backquotes, "
        "no `export`, `if [ … ]` or `for … do`, and `$NAME` is only known at the prompt. Programs, pipes, "
        "`&&`, `||`, `;`, quotes, file name patterns and `>` are written as in other shells. "
        "Prefer one simple command per call: the user is asked about whatever is not obviously harmless."
    };

    constexpr auto ExploreInstructions = std::string_view {
        "You are a codebase exploration agent. Your task is to answer questions about the codebase "
        "by reading files, searching with grep, and listing files with glob. "
        "Be thorough but concise. Reference file paths with line numbers. "
        "Do not ask follow-up questions — produce a complete answer. "
        "Do not suggest code changes — only report findings."
    };

    /// @return What git writes, without the line breaks at its end; empty if it fails.
    std::string askGit(std::filesystem::path const& folder,
                       std::vector<std::string> arguments,
                       core::Environment const& environment)
    {
        arguments.insert(arguments.begin(), { "-C", core::platform::normalizePath(folder) });
        auto const result = platform::captureOutput("git", arguments, environment);
        if (!result || result->exitCode != 0)
            return {};
        auto const& output = result->standardOutput;
        return output.substr(0, output.find_last_not_of("\r\n") + 1);
    }

    /// @return A path with `~` in place of the home.
    std::string shownPath(std::filesystem::path const& folder, core::Environment const& environment)
    {
        auto path = core::platform::normalizePath(folder);
        auto const home = core::platform::homeDirectory(environment);
        if (!home)
            return path;
        auto const start = core::platform::normalizePath(*home);
        if (start.empty() || !path.starts_with(start)
            || (path.size() > start.size() && path[start.size()] != '/'))
            return path;
        return "~" + path.substr(start.size());
    }
} // namespace

AgentContext buildAgentContext(std::filesystem::path const& folder, core::Environment const& environment)
{
    auto project = agent::ProjectContext {};
    try
    {
        project = agent::ProjectContextLoader::load(folder);
    }
    catch (std::filesystem::filesystem_error const&)
    {
        // Somebody changes the files at the same time. The agent can look for itself.
        project = {};
    }
    auto context = AgentContext {
        .systemPrompt = {},
        .exploreSystemPrompt = {},
        .gitBranch = askGit(folder, { "rev-parse", "--abbrev-ref", "HEAD" }, environment),
        .projectPath = shownPath(folder, environment),
        .filePaths = std::move(project.filePaths),
    };

    auto const build = [&](std::string_view instructions, std::string status) {
        auto builder = agent::SystemPromptBuilder {};
        builder.setBaseInstructions(std::string { instructions });
        builder.setWorkingDirectory(core::platform::normalizePath(folder));
        builder.setShellInfo("endo");
        builder.setProjectRules(project.rulesFiles);
        builder.setGlobalRules(project.globalRules);
        builder.setMemoryFiles(project.memoryFiles);
        builder.setFileTree(project.fileTree);
        builder.setGitBranch(context.gitBranch);
        builder.setGitStatus(std::move(status));
        return builder.build();
    };
    auto status = std::string {};
    if (!context.gitBranch.empty())
        status = askGit(folder, { "status", "--porcelain" }, environment).empty() ? "clean" : "has changes";
    context.systemPrompt = build(Instructions, status);
    context.exploreSystemPrompt = build(ExploreInstructions, {});
    return context;
}

} // namespace endo::agentmode
