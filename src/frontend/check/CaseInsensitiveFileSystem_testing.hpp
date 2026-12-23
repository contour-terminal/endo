// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/platform/PathUtils.hpp>

#include <algorithm>
#include <expected>
#include <initializer_list>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <frontend/check/AliasingFileSystem_testing.hpp>

namespace endo::frontend::testing
{

/// A file system in memory that ignores case, as those of macOS and Windows do: a file is found under any
/// spelling, and a listing shows the one that it was made with.
class CaseInsensitiveFileSystem final: public AliasingFileSystem
{
  public:
    /// @param files The files.
    explicit CaseInsensitiveFileSystem(std::initializer_list<core::platform::testing::FileEntry> files):
        AliasingFileSystem { files }
    {
    }

    /// Makes the listing of a folder fail, while its files can still be read.
    /// @param folder The folder, spelled as it was made.
    void denyListing(Path folder) { _unlisted = std::move(folder); }

    [[nodiscard]] Result<std::vector<DirectoryEntry>> listDirectory(Path const& path) const override
    {
        if (stored(path) == _unlisted)
            return std::unexpected { std::string { "permission denied" } };
        return AliasingFileSystem::listDirectory(path);
    }

  private:
    /// Parts of the path that do not exist stay as they are.
    [[nodiscard]] Path stored(Path const& path) const override
    {
        auto const whole = files().weaklyCanonical(path);
        auto result = whole.root_path();
        for (auto const& part: whole.relative_path())
        {
            auto const name = core::platform::normalizePath(part);
            auto const entries = files().listDirectory(result).value_or(std::vector<DirectoryEntry> {});
            auto const entry = std::ranges::find_if(entries, [&](DirectoryEntry const& candidate) {
                return core::platform::equalsCaseInsensitive(
                    core::platform::normalizePath(candidate.path.filename()), name);
            });
            result /= entry != entries.end() ? entry->path.filename() : part;
        }
        return result;
    }

    std::optional<Path> _unlisted; ///< The folder that cannot be listed.
};

} // namespace endo::frontend::testing
