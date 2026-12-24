// SPDX-License-Identifier: Apache-2.0
#include "ReplaceFile.hpp"

#include <format>
#include <ranges>

namespace endo
{

namespace
{
    /// How often a name for the new content is tried.
    constexpr auto NameAttempts = 100;

    /// Creates an empty file beside another one, so that it can be renamed over that one.
    [[nodiscard]] std::expected<std::filesystem::path, std::string> createBeside(
        core::platform::FileSystem const& files, std::filesystem::path const& target)
    {
        auto failure = std::string {};
        for (auto const attempt: std::views::iota(0, NameAttempts))
        {
            auto name = target;
            name += std::format(".endo-{}.tmp", attempt);
            auto const created = files.createNewFile(name);
            if (created)
                return name;
            failure = created.error();
            // Another name helps only if this one is taken.
            if (!files.exists(name) && !files.isSymlink(name))
                break;
        }
        return std::unexpected { failure };
    }
} // namespace

std::expected<void, std::string> replaceContent(core::platform::FileSystem const& files,
                                                std::filesystem::path const& path,
                                                std::string_view content)
{
    // A link stays one: what it points at is replaced.
    auto const target = files.isSymlink(path) ? files.weaklyCanonical(path) : path;
    auto const permissions = files.permissions(target);
    if (!permissions)
        return std::unexpected { permissions.error() };
    if ((*permissions & std::filesystem::perms::owner_write) == std::filesystem::perms::none)
        return std::unexpected { std::string { "the file is read-only" } };
    auto const temporary = createBeside(files, target);
    if (!temporary)
        return std::unexpected { temporary.error() };
    auto const written = files.writeFile(*temporary, content)
                             .and_then([&] { return files.syncFile(*temporary); })
                             .and_then([&] { return files.setPermissions(*temporary, *permissions); })
                             .and_then([&] { return files.replaceFile(*temporary, target); });
    if (!written)
    {
        // The failure to tell is the one above; that of removing is only added.
        auto const removed = files.remove(*temporary);
        if (!removed)
            return std::unexpected { written.error() + "; " + removed.error() };
    }
    return written;
}

} // namespace endo
