// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Generator.hpp>
#include <core/platform/FileSystem.hpp>
#include <core/platform/PathUtils.hpp>
#include <core/platform/testing/InMemoryFileSystem.hpp>

#include <algorithm>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <initializer_list>
#include <istream>
#include <memory>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace endo::frontend::testing
{

/// A file system in memory that ignores case, as those of macOS and Windows do: a file is found under any
/// spelling, and a listing shows the one that it was made with.
class CaseInsensitiveFileSystem final: public core::platform::FileSystem
{
  public:
    using Path = std::filesystem::path;
    template <typename T>
    using Result = std::expected<T, std::string>;

    /// @param files The files.
    explicit CaseInsensitiveFileSystem(std::initializer_list<core::platform::testing::FileEntry> files):
        _files { files }
    {
    }

    /// Makes the listing of a folder fail, while its files can still be read.
    /// @param folder The folder, spelled as it was made.
    void denyListing(Path folder) { _unlisted = std::move(folder); }

    [[nodiscard]] bool exists(Path const& path) const override { return _files.exists(stored(path)); }

    [[nodiscard]] bool isDirectory(Path const& path) const override
    {
        return _files.isDirectory(stored(path));
    }

    [[nodiscard]] bool isRegularFile(Path const& path) const override
    {
        return _files.isRegularFile(stored(path));
    }

    [[nodiscard]] bool isSymlink(Path const& path) const override { return _files.isSymlink(stored(path)); }

    [[nodiscard]] bool isExecutableFile(Path const& path) const override
    {
        return _files.isExecutableFile(stored(path));
    }

    [[nodiscard]] Path weaklyCanonical(Path const& path) const override { return stored(path); }

    [[nodiscard]] Path currentPath() const override { return _files.currentPath(); }

    [[nodiscard]] Result<std::string> readFile(Path const& path) const override
    {
        return _files.readFile(stored(path));
    }

    [[nodiscard]] Result<void> writeFile(Path const& path, std::string_view content) const override
    {
        return _files.writeFile(stored(path), content);
    }

    [[nodiscard]] Result<void> appendFile(Path const& path, std::string_view content) const override
    {
        return _files.appendFile(stored(path), content);
    }

    [[nodiscard]] Result<std::unique_ptr<std::istream>> openRead(Path const& path) const override
    {
        return _files.openRead(stored(path));
    }

    [[nodiscard]] Result<std::unique_ptr<std::ostream>> openWrite(
        Path const& path, core::platform::WriteMode mode) const override
    {
        return _files.openWrite(stored(path), mode);
    }

    [[nodiscard]] Result<std::unique_ptr<std::iostream>> openReadWrite(Path const& path) const override
    {
        return _files.openReadWrite(stored(path));
    }

    [[nodiscard]] Result<void> createDirectory(Path const& path) const override
    {
        return _files.createDirectory(stored(path));
    }

    [[nodiscard]] Result<void> createDirectories(Path const& path) const override
    {
        return _files.createDirectories(stored(path));
    }

    [[nodiscard]] Result<bool> remove(Path const& path) const override { return _files.remove(stored(path)); }

    [[nodiscard]] Result<std::uintmax_t> removeAll(Path const& path) const override
    {
        return _files.removeAll(stored(path));
    }

    [[nodiscard]] Result<void> copyFile(Path const& from,
                                        Path const& to,
                                        core::platform::OverwritePolicy policy) const override
    {
        return _files.copyFile(stored(from), stored(to), policy);
    }

    [[nodiscard]] Result<void> rename(Path const& from, Path const& to) const override
    {
        return _files.rename(stored(from), to);
    }

    [[nodiscard]] Result<std::vector<DirectoryEntry>> listDirectory(Path const& path) const override
    {
        if (stored(path) == _unlisted)
            return std::unexpected { std::string { "permission denied" } };
        return _files.listDirectory(stored(path));
    }

    [[nodiscard]] core::Generator<DirectoryEntry> walkDirectoryRecursive(
        Path path, std::error_code* outError) const override
    {
        return _files.walkDirectoryRecursive(stored(path), outError);
    }

    [[nodiscard]] Result<std::uintmax_t> fileSize(Path const& path) const override
    {
        return _files.fileSize(stored(path));
    }

    [[nodiscard]] Result<std::filesystem::file_time_type> lastWriteTime(Path const& path) const override
    {
        return _files.lastWriteTime(stored(path));
    }

    [[nodiscard]] Result<std::filesystem::perms> permissions(Path const& path) const override
    {
        return _files.permissions(stored(path));
    }

    [[nodiscard]] Result<void> setPermissions(Path const& path, std::filesystem::perms perms) const override
    {
        return _files.setPermissions(stored(path), perms);
    }

    [[nodiscard]] Result<Path> createTempFile(std::string_view prefix) const override
    {
        return _files.createTempFile(prefix);
    }

  private:
    /// @return The path with the spelling that the files have; parts that do not exist stay as they are.
    [[nodiscard]] Path stored(Path const& path) const
    {
        auto const whole = _files.weaklyCanonical(path);
        auto result = whole.root_path();
        for (auto const& part: whole.relative_path())
        {
            auto const name = core::platform::normalizePath(part);
            auto const entries = _files.listDirectory(result).value_or(std::vector<DirectoryEntry> {});
            auto const entry = std::ranges::find_if(entries, [&](DirectoryEntry const& candidate) {
                return core::platform::equalsCaseInsensitive(
                    core::platform::normalizePath(candidate.path.filename()), name);
            });
            result /= entry != entries.end() ? entry->path.filename() : part;
        }
        return result;
    }

    core::platform::testing::InMemoryFileSystem _files;
    std::optional<Path> _unlisted; ///< The folder that cannot be listed.
};

} // namespace endo::frontend::testing
