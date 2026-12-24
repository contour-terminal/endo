// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <ranges>
#include <system_error>

#include <agent/ProjectFolder.hpp>

namespace endo::agent
{

namespace
{
    /// Files and folders that a program reads and obeys by itself, in lower case: they name commands to run,
    /// or what an agent is told or allowed to do.
    constexpr auto ObeyedNames = std::to_array<std::string_view>({
        ".bash_login", ".bash_logout",   ".bash_profile",  ".bashrc",         ".cargo",
        ".claude",     ".config",        ".cursor",        ".devcontainer",   ".direnv",
        ".emacs.d",    ".endo",          ".envrc",         ".exrc",           ".gdbinit",
        ".git",        ".gitattributes", ".gitconfig",     ".githooks",       ".gitmodules",
        ".husky",      ".idea",          ".lldbinit",      ".local-env.endo", ".mcp.json",
        ".mise.toml",  ".npmrc",         ".nvim.lua",      ".nvimrc",         ".pre-commit-config.yaml",
        ".profile",    ".ssh",           ".tool-versions", ".vimrc",          ".vscode",
        ".yarnrc",     ".yarnrc.yml",    ".zed",           ".zprofile",       ".zshenv",
        ".zshrc",      "agent.yml",
        "head", // With `config`, `objects` and `refs` beside it, git takes any folder for a repository.
        "init.endo",   "mise.toml",
    });

    /// @return A part of a path as the most lenient file system compares it: no difference between `A` and
    ///         `a`; without the dots and blanks at the end and the `:stream` of Windows; and without
    ///         characters that are not ASCII, since macOS ignores some of them.
    [[nodiscard]] std::string comparable(std::filesystem::path const& part)
    {
        auto result = std::string {};
        for (auto const c: part.generic_u8string())
        {
            if (c == u8':')
                break;
            if (c >= u8'A' && c <= u8'Z')
                result += static_cast<char>(c - u8'A' + u8'a');
            else if (c < 0x80)
                result += static_cast<char>(c);
        }
        result.erase(result.find_last_not_of(". ") + 1);
        return result;
    }

    [[nodiscard]] bool isObeyed(std::filesystem::path const& part)
    {
        auto const name = comparable(part);
        // `git~1` is the short name of `.git` on Windows.
        return std::ranges::binary_search(ObeyedNames, name) || name.starts_with("git~");
    }

    /// @return Whether a path is a folder or below it. Both absolute and without `..`.
    [[nodiscard]] bool isBelow(std::filesystem::path const& path, std::filesystem::path const& folder)
    {
        return std::ranges::mismatch(folder, path).in1 == folder.end();
    }

    /// @return Where a path leads; nothing if a link in it cannot be followed.
    [[nodiscard]] std::optional<std::filesystem::path> followed(std::filesystem::path const& path)
    {
        auto error = std::error_code {};
        auto result = std::filesystem::weakly_canonical(path, error);
        if (error || !result.is_absolute())
            return std::nullopt;
        // A link to nowhere is left as it is, but writing to it would make the file that it names.
        auto part = std::filesystem::path {};
        for (auto const& each: result)
        {
            part /= each;
            auto const status = std::filesystem::symlink_status(part, error);
            if (std::filesystem::is_symlink(status))
                return std::nullopt;
            if (!std::filesystem::exists(status))
                break;
        }
        if (!result.has_filename())
            result = result.parent_path();
        return result;
    }
} // namespace

static_assert(std::ranges::is_sorted(ObeyedNames));

ProjectFolder::ProjectFolder(std::filesystem::path const& folder,
                             std::optional<std::filesystem::path> const& home)
{
    auto const real = followed(folder);
    if (!real)
        return;
    _folder = *real;
    auto const realHome = home ? followed(*home) : std::nullopt;
    _isUsable = realHome && !isBelow(*realHome, _folder);
}

std::optional<std::filesystem::path> ProjectFolder::resolve(std::filesystem::path const& path) const
{
    if (_folder.empty() || path.native().contains(std::filesystem::path::value_type {}))
        return std::nullopt;
    return followed(_folder / path);
}

PathPlace ProjectFolder::placeOf(std::filesystem::path const& path) const
{
    auto const target = resolve(path);
    if (!_isUsable || !target || !isBelow(*target, _folder))
        return PathPlace::Outside;
    // Of the whole path, for a project that is itself in such a folder.
    return std::ranges::any_of(*target, isObeyed) ? PathPlace::Protected : PathPlace::Inside;
}

PathPlace ProjectFolder::placeOfPattern(std::string_view word) const
{
    // Only patterns in the last part: the others can lead through any folder.
    auto const slash = word.rfind('/');
    auto const folder =
        slash == std::string_view::npos ? std::string_view { "." } : word.substr(0, slash + 1);
    if (folder.find_first_of("*?[") != std::string_view::npos || word.contains("**"))
        return PathPlace::Outside;
    auto place = placeOf(folder);
    auto const target = resolve(folder);
    if (place == PathPlace::Outside || !target)
        return PathPlace::Outside;

    auto error = std::error_code {};
    for (auto const& entry: std::filesystem::directory_iterator { *target, error })
        place = std::min(place, placeOf(entry.path()));
    // It could not be read to its end, so nobody knows what is in there.
    return error && std::filesystem::exists(*target) ? PathPlace::Outside : place;
}

PathPlace ProjectFolder::placeOfWord(std::string_view word) const
{
    // `~` is a home directory, and `...` takes the words of a list, which can be anything.
    if (word.starts_with('~') || word.starts_with("..."))
        return PathPlace::Outside;
    if (auto const equals = word.find('='); equals != std::string_view::npos)
        return std::min(word.starts_with('-') ? PathPlace::Inside : placeOf(word),
                        placeOfWord(word.substr(equals + 1)));
    if (word.size() > 1 && word.starts_with('-'))
    {
        if (word.starts_with("--"))
            return PathPlace::Inside;
        // In `-xfpath`, only the command knows which letter the path stands behind.
        auto place = PathPlace::Inside;
        for (auto const start: std::views::iota(std::size_t { 2 }, word.size()))
            if (word[start] != '-')
                place = std::min(place, placeOfWord(word.substr(start)));
        return place;
    }
    if (word.find_first_of("*?[") != std::string_view::npos)
        return placeOfPattern(word);
    return placeOf(word);
}

PathPlace placeOfWord(std::optional<ProjectFolder> const& project, std::string_view word)
{
    return project ? project->placeOfWord(word) : PathPlace::Outside;
}

} // namespace endo::agent
