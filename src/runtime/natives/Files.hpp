// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/platform/FileSystem.hpp>
#include <core/platform/WorkingDirectory.hpp>

#include <cstdint>
#include <expected>
#include <istream>
#include <memory>
#include <optional>
#include <ostream>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <vector>

#include <runtime/natives/Calendar.hpp>
#include <runtime/natives/Paths.hpp>
#include <runtime/natives/System.hpp>

namespace endo::runtime::natives
{

/// An entry of a directory. A symbolic link is described itself, and not what it leads to.
struct FileInfo
{
    std::string name;       ///< Its name in the directory.
    int64_t size = 0;       ///< In bytes.
    int64_t mode = 0;       ///< The permissions, as on Unix.
    DateTime mtime;         ///< The last change.
    bool isDir = false;     ///< Whether it is a directory.
    bool isSymlink = false; ///< Whether it is a symbolic link.
    std::string target;     ///< Where a symbolic link points to; empty for others.
    std::string path;       ///< Its absolute path.
};

/// `ls` and `File.*`. An error is a message for people.
class Files
{
  public:
    /// What the functions work with. All of it must outlive the object.
    struct Dependencies
    {
        core::platform::FileSystem const& files;           ///< Reads and writes.
        core::platform::WorkingDirectory const& directory; ///< Where relative paths start.
        EntryReader const& entries;                        ///< Describes the entries of directories.
        PathStyle pathStyle = PathStyle::Posix;            ///< How paths are written.
    };

    /// The number of an open file.
    using Handle = int64_t;

    /// @param dependencies What the functions work with.
    explicit Files(Dependencies const& dependencies) noexcept: _dependencies { dependencies } {}

    /// @param path A directory; a file, for only that; or a directory and a pattern with `*`, `?` or `[…]`.
    ///             A `\` makes a character ordinary, see commands::readListedPath().
    /// @return The entries by their names, or why they cannot be read.
    [[nodiscard]] std::expected<std::vector<FileInfo>, std::string> list(std::string_view path) const;

    /// @param path The file.
    /// @param mode `r`, `w`, `a` or `rw`.
    /// @return A number that no other file of this object ever gets, or why the file cannot be opened.
    [[nodiscard]] std::expected<Handle, std::string> open(std::string_view path, std::string_view mode);

    /// Closes a file. Does nothing if it is closed already.
    /// @param handle What open() returned.
    void close(Handle handle);

    /// @return A number that is larger than those of all files so far, and not than those of later ones.
    [[nodiscard]] Handle nextHandle() const noexcept { return _nextHandle; }

    /// Closes files that are still open.
    /// @param first Files with smaller numbers stay open.
    void closeFrom(Handle first);

    /// Closes all files that are still open.
    void closeAll() { closeFrom(0); }

    /// @param handle What open() returned.
    /// @return The next line without its line feed, nothing at the end of the file, or why it cannot be read.
    [[nodiscard]] std::expected<std::optional<std::string>, std::string> readLine(Handle handle);

    /// @param handle What open() returned.
    /// @param into Gets the next bytes, whatever they are.
    /// @return How many there were; 0 at the end of the file. Or why it cannot be read.
    [[nodiscard]] std::expected<std::size_t, std::string> read(Handle handle, std::span<char> into);

    /// @param handle What open() returned.
    /// @param bytes What to write.
    /// @return Nothing, or why it failed.
    [[nodiscard]] std::expected<void, std::string> write(Handle handle, std::string_view bytes);

    /// @param path The file.
    /// @return All of its text, or why it cannot be read.
    [[nodiscard]] std::expected<std::string, std::string> readAll(std::string_view path) const;

    /// Writes a new file or replaces the content of one.
    /// @param path The file.
    /// @param content What to write.
    /// @return Nothing, or why it failed.
    [[nodiscard]] std::expected<void, std::string> writeAll(std::string_view path,
                                                            std::string_view content) const;

    /// Writes to the end of a file, which is made if there is none.
    /// @param path The file.
    /// @param content What to write.
    /// @return Nothing, or why it failed.
    [[nodiscard]] std::expected<void, std::string> appendAll(std::string_view path,
                                                             std::string_view content) const;

    /// @param path The file.
    /// @return The number of its bytes, or why that cannot be told, as for a directory.
    [[nodiscard]] std::expected<int64_t, std::string> size(std::string_view path) const;

    /// @param path A path.
    /// @return Whether it leads to a file or directory.
    [[nodiscard]] bool exists(std::string_view path) const;

    /// Removes a file, an empty directory, or a symbolic link but not what it leads to.
    /// @param path What to remove.
    /// @return Nothing, also if there was nothing at the path; or why it failed.
    [[nodiscard]] std::expected<void, std::string> remove(std::string_view path) const;

  private:
    /// An open file. At most one of the two streams is there.
    struct OpenFile
    {
        std::unique_ptr<std::istream> reader; ///< Set if the file was opened to be read.
        std::unique_ptr<std::ostream> writer; ///< Set if the file was opened only to be written.
    };

    /// Opens a file, or says why it cannot.
    using Opener = std::expected<OpenFile, std::string> (*)(core::platform::FileSystem const& files,
                                                            std::filesystem::path const& path);

    /// A mode of open().
    struct Mode
    {
        std::string_view name; ///< Its text.
        Opener open = nullptr; ///< What it does.
    };

    /// @return All modes of open().
    [[nodiscard]] static std::span<Mode const> modes();

    /// @return Where a relative path leads: from Dependencies::directory, which can be another directory than
    ///         that of the process, from where the file system starts.
    ///         It fails for a relative path if that directory is not there any more, or cannot be read.
    [[nodiscard]] std::expected<std::filesystem::path, std::string> fromDirectory(
        std::filesystem::path const& path) const;

    /// @param action What is to be done, for the message.
    /// @return The path for the file system, or why there is none.
    [[nodiscard]] std::expected<std::filesystem::path, std::string> placeOf(std::string_view action,
                                                                            std::string_view path) const;

    /// Describes one entry.
    [[nodiscard]] std::expected<FileInfo, std::error_code> describe(std::filesystem::path const& path,
                                                                    std::string name,
                                                                    std::string absolutePath) const;

    /// @return An absolute path to the same place.
    [[nodiscard]] std::expected<std::string, std::string> absolute(std::filesystem::path const& path) const;

    Dependencies _dependencies;                 ///< What the functions work with.
    std::unordered_map<Handle, OpenFile> _open; ///< The files that are open.
    Handle _nextHandle = 1;                     ///< For the next file.
};

} // namespace endo::runtime::natives
