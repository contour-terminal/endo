// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Environment.hpp>
#include <core/platform/FileSystem.hpp>

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

#include <agent/CommandNames.hpp>
#include <frontend/prompt/PromptScope.hpp>
#include <frontend/syntax/WordScope.hpp>

namespace endo::agentmode
{

/// Tells whether a name still means the usual command where the lines of the agent run, so that nothing that
/// was defined under the name of a harmless command runs without a question.
class CommandNames
{
  public:
    /// What it looks at. All that is referred to must outlive this object.
    struct Parts
    {
        frontend::syntax::WordScope const& session; ///< What is defined where the lines run.
        core::Environment const& environment;       ///< The environment of the lines.
        core::platform::FileSystem const& files;    ///< Has the programs.
        std::filesystem::path folder;               ///< Where the lines run.
        /// PATH when the shell started. If it is another one now, no program is a usual one.
        std::optional<std::string> startPath;
    };

    /// @param parts What it looks at.
    explicit CommandNames(Parts parts);

    /// @param name A name without a path.
    /// @return Command if nothing is defined under this name, and it is a built-in command, or a program in a
    ///         folder of PATH that does not depend on where the lines run.
    [[nodiscard]] agent::NameMeaning meaningOf(std::string_view name) const;

  private:
    Parts _parts;
};

/// @return What is defined where a line of LineRunner runs: only what every new `endo -c` has. What the user
///         or an earlier line has defined is not there.
[[nodiscard]] frontend::PromptScope newSession();

} // namespace endo::agentmode
