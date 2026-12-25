// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <agent/PermissionManager.hpp>
#include <agent/ProjectFolder.hpp>
#include <nlohmann/json.hpp>

namespace endo::agent
{

/// A call of git that the agent asks for.
struct GitCall
{
    std::string subcommand;        ///< Such as "status"; empty if none was given.
    std::vector<std::string> args; ///< What follows it.
};

/// Reads the arguments of the git tool. Arguments that are no texts are left out.
/// @param arguments The JSON arguments.
/// @return The call.
[[nodiscard]] auto gitCall(nlohmann::json const& arguments) -> GitCall;

/// Judges a call. Only what is known to change nothing is ReadOnly, and only what is known to do no more than
/// to add to the repository is Mutating.
/// Neither if it names a file that needs a question: one out of the project, or, for a call that changes
/// something, one that a program obeys by itself.
/// @param call The call.
/// @param project Where it runs. Without it, all files are out of the project.
/// @return Its risk.
[[nodiscard]] auto classifyGitCall(GitCall const& call, std::optional<ProjectFolder> const& project)
    -> ToolRisk;

/// Writes a call as a line for the shell. Each argument stays one word, whatever is in it.
/// @param call The call.
/// @return The line.
[[nodiscard]] auto gitCommandLine(GitCall const& call) -> std::string;

/// Writes a text as one word of a typed line, in quotes if it needs them.
/// @param text Any text.
/// @return The word. It means exactly the text.
[[nodiscard]] auto quotedWord(std::string_view text) -> std::string;

} // namespace endo::agent
