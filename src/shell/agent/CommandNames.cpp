// SPDX-License-Identifier: Apache-2.0
#include <shell/agent/CommandNames.hpp>

#include <algorithm>
#include <utility>

#include <commands/Table.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <platform/ProgramSearch.hpp>

namespace endo::agentmode
{

namespace
{
    /// @return Whether a path is in a folder or below it. Both without `..`.
    [[nodiscard]] bool isInside(std::filesystem::path const& path, std::filesystem::path const& folder)
    {
        return std::ranges::mismatch(folder, path).in1 == folder.end();
    }
} // namespace

CommandNames::CommandNames(Parts parts): _parts { std::move(parts) }
{
}

agent::NameMeaning CommandNames::meaningOf(std::string_view name) const
{
    using agent::NameMeaning;
    // As the parser sees it: a name of the library, which has a function `ls`, hides no command.
    if (_parts.session.meaningOf(name).origin == frontend::syntax::WordOrigin::User)
        return NameMeaning::Unknown;
    // For options that some built-in commands do not have, as in `ls -Z`, the program in PATH takes over.
    auto const* const builtin = commands::findCommand(name);
    if (builtin != nullptr && !builtin->systemProgram && !builtin->spawnsChild)
        return NameMeaning::Command;

    if (_parts.environment.get("PATH") != _parts.startPath)
        return NameMeaning::Unknown;
    if (!std::ranges::all_of(platform::pathDirectories(_parts.environment),
                             [](auto const& directory) { return directory.is_absolute(); }))
        return NameMeaning::Unknown;
    auto const found =
        platform::searchPath(_parts.environment, _parts.files, name, platform::SearchExtent::First);
    if (found.empty())
        return builtin != nullptr && !builtin->spawnsChild ? NameMeaning::Command : NameMeaning::Unknown;
    // The agent changes the files of the project, so a program from there can be anything.
    auto const program = std::filesystem::path { found.front() }.lexically_normal();
    return !isInside(program, _parts.folder.lexically_normal()) ? NameMeaning::Command : NameMeaning::Unknown;
}

frontend::PromptScope newSession()
{
    return frontend::PromptScope { frontend::Catalogue::builtIn() };
}

} // namespace endo::agentmode
