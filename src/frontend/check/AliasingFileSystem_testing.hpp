// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Generator.hpp>
#include <core/platform/FileSystem.hpp>
#include <core/platform/testing/InMemoryFileSystem.hpp>

#include <cstdint>
#include <expected>
#include <filesystem>
#include <initializer_list>
#include <istream>
#include <memory>
#include <ostream>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace endo::frontend::testing
{

/// A file system in memory that gives some files more than one path. A derived class says which.
class AliasingFileSystem: public core::platform::FileSystem
{
  public:
    using Path = std::filesystem::path;
    template <typename T>
    using Result = std::expected<T, std::string>;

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

  protected:
    /// @param files The files.
    explicit AliasingFileSystem(std::initializer_list<core::platform::testing::FileEntry> files):
        _files { files }
    {
    }

    /// @return The files under their own paths.
    [[nodiscard]] core::platform::testing::InMemoryFileSystem& files() noexcept { return _files; }

    [[nodiscard]] core::platform::testing::InMemoryFileSystem const& files() const noexcept { return _files; }

  private:
    /// @return The path that the file was made with.
    [[nodiscard]] virtual Path stored(Path const& path) const = 0;

    core::platform::testing::InMemoryFileSystem _files;
};

} // namespace endo::frontend::testing
