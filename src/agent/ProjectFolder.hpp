// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file ProjectFolder.hpp
/// Which files an agent may read or change without a question of its own.

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

#include <agent/CommandNames.hpp>

namespace endo::agent
{

/// Where a path leads.
enum class PathPlace : uint8_t
{
    Outside,   ///< Out of the project, or nobody can tell.
    Protected, ///< To a file of the project that a program obeys by itself, such as `.git/config` or
               ///< `.envrc`.
    Inside,    ///< To any other file or folder of the project.
};

/// The folder in which an agent works. It decides by where a path really leads: behind all symbolic links and
/// `..`, as the file system is now.
class ProjectFolder
{
  public:
    /// @param folder The folder; relative paths start there.
    /// @param home The home directory. If the folder is it or contains it, nothing is inside of the project:
    ///             it would have the keys and settings of the user. The same if nobody knows the home.
    ProjectFolder(std::filesystem::path const& folder, std::optional<std::filesystem::path> const& home);

    /// @param path A path as an agent wrote it.
    /// @return Where it leads, absolute; nothing if that cannot be told, such as for a link to nowhere.
    [[nodiscard]] std::optional<std::filesystem::path> resolve(std::filesystem::path const& path) const;

    /// @param path A path as an agent wrote it.
    /// @return Where it leads.
    [[nodiscard]] PathPlace placeOf(std::filesystem::path const& path) const;

    /// Judges a word of a command, whatever the command takes it for: a path, a pattern of the shell, or
    /// something with a path in it, as in `--file=x`, `-fx` and `DIR=x`.
    /// @param word The word without its quotes.
    /// @return The place that it leads to, in the worst case.
    [[nodiscard]] PathPlace placeOfWord(std::string_view word) const;

  private:
    [[nodiscard]] PathPlace placeOfPattern(std::string_view word) const;

    std::filesystem::path _folder;
    bool _isUsable = false; ///< Whether anything counts as inside.
};

/// What has to be known about the place where a command runs, to tell how risky it is.
struct CommandPlace
{
    NameLookup meaningOf; ///< What names mean there. Empty: nobody knows.
    std::optional<ProjectFolder> project =
        std::nullopt; ///< Where it runs. Without it, all files are outside.
};

/// @param project The folder of the project, if there is one.
/// @param word See ProjectFolder::placeOfWord().
/// @return The place; Outside without a project.
[[nodiscard]] PathPlace placeOfWord(std::optional<ProjectFolder> const& project, std::string_view word);

} // namespace endo::agent
