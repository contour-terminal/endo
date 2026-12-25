// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <span>
#include <system_error>
#include <utility>

#include <commands/Patterns.hpp>
#include <platform/DirectoryListing.hpp>
#include <runtime/natives/Files.hpp>
#include <runtime/natives/SystemText.hpp>

namespace endo::runtime::natives
{

namespace
{
    namespace fs = std::filesystem;

    /// How much readAll() reads at once.
    constexpr auto ChunkSize = std::size_t { 64 * 1024 };

    /// The message for something that failed at a path.
    std::string failure(std::string_view action, std::string_view path, std::string_view reason)
    {
        return toValidUtf8(std::format("cannot {} '{}': {}", action, path, reason));
    }

    /// A path for the system, or the message why there is none.
    std::expected<fs::path, std::string> systemPath(std::string_view action, std::string_view path)
    {
        if (auto result = toSystemPath(path))
            return *std::move(result);
        return std::unexpected(failure(action, path, "no path can contain the code point 0"));
    }

    /// Whether relative paths of @p files start in @p directory, as far as the system tells.
    bool isWhereFilesStart(core::platform::FileSystem const& files, fs::path const& directory)
    {
        try
        {
            return files.currentPath() == directory;
        }
        catch (fs::filesystem_error const&)
        {
            return false;
        }
    }

    /// Whether nothing can be at @p path since a part in front of the last one is a file.
    bool leadsThroughFile(core::platform::FileSystem const& files, fs::path const& path)
    {
        auto parent = path.parent_path();
        while (!files.exists(parent) && parent != parent.parent_path())
            parent = parent.parent_path();
        return files.exists(parent) && !files.isDirectory(parent);
    }

    /// Whether @p directory still has the entry @p path, as far as the system tells.
    bool isListed(core::platform::FileSystem const& files, fs::path const& directory, fs::path const& path)
    {
        auto const entries = files.listDirectory(directory);
        return !entries
               || std::ranges::contains(*entries, path, &core::platform::FileSystem::DirectoryEntry::path);
    }
} // namespace

std::expected<std::vector<FileInfo>, std::string> Files::list(std::string_view path) const
{
    constexpr auto Action = std::string_view { "list" };
    // `Command.quote` and the prompt put a `\` in front of what is meant as written.
    auto const read =
        commands::readListedPath(path,
                                 _dependencies.pathStyle == PathStyle::Windows ? commands::PathStyle::Windows
                                                                               : commands::PathStyle::Posix);
    if (!read)
        return std::unexpected(failure(Action, path, read.error()));

    // The entries get their paths from what is written, and the system is asked at the place that it means.
    auto const written = systemPath(Action, read->path);
    if (!written)
        return std::unexpected(written.error());
    auto const found = fromDirectory(*written);
    if (!found)
        return std::unexpected(failure(Action, read->path, found.error()));
    auto const& place = *found;

    auto const lastPart = fromSystemPath(written->filename());
    auto const isPattern = static_cast<bool>(read->matches);
    if (!isPattern && !_dependencies.files.isDirectory(place))
    {
        auto const absolutePath = absolute(*written);
        if (!absolutePath)
            return std::unexpected(absolutePath.error());
        auto file = describe(place, lastPart, *absolutePath);
        if (!file)
            return std::unexpected(
                failure(Action, read->path, std::format("{}{}", file.error().message(), read->hint)));
        auto result = std::vector<FileInfo> {};
        result.push_back(*std::move(file));
        return result;
    }

    auto const directoryOf = [&](fs::path const& it) {
        auto directory = isPattern ? it.parent_path() : it;
        return directory.empty() ? fs::path { "." } : directory;
    };
    auto const directory = directoryOf(place);
    auto const absoluteDirectory = absolute(directoryOf(*written));
    if (!absoluteDirectory)
        return std::unexpected(absoluteDirectory.error());
    auto const entries = platform::listByName(_dependencies.files, directory);
    if (!entries)
        return std::unexpected(std::format("{}{}", toValidUtf8(entries.error()), read->hint));

    auto result = std::vector<FileInfo> {};
    for (auto const& [systemName, entry]: *entries)
    {
        auto name = toValidUtf8(systemName);
        if (isPattern && !read->matches(name))
            continue;
        auto absolutePath = pathJoin(_dependencies.pathStyle, *absoluteDirectory, name);
        auto info = describe(entry.path, std::move(name), std::move(absolutePath));
        if (info)
            result.push_back(*std::move(info));
        // Windows denies access to an entry that is being removed, so the error alone does not tell.
        else if (info.error() != std::errc::no_such_file_or_directory
                 && isListed(_dependencies.files, directory, entry.path))
            return std::unexpected(failure(Action, fromSystemPath(entry.path), info.error().message()));
    }
    return result;
}

std::expected<Files::Handle, std::string> Files::open(std::string_view path, std::string_view mode)
{
    constexpr auto Action = std::string_view { "open" };
    auto const known = modes();
    auto const found = std::ranges::find(known, mode, &Mode::name);
    if (found == known.end())
        return std::unexpected(failure(Action, path, std::format("there is no mode '{}'", mode)));
    return placeOf(Action, path).and_then([&](fs::path const& place) {
        return found->open(_dependencies.files, place)
            .transform([&](OpenFile file) {
                auto const handle = _nextHandle++;
                _open.emplace(handle, std::move(file));
                return handle;
            })
            .transform_error([&](std::string const& reason) { return failure(Action, path, reason); });
    });
}

void Files::close(Handle handle)
{
    _open.erase(handle);
}

void Files::closeFrom(Handle first)
{
    std::erase_if(_open, [first](auto const& file) { return file.first >= first; });
}

std::expected<std::optional<std::string>, std::string> Files::readLine(Handle handle)
{
    auto const found = _open.find(handle);
    if (found == _open.end())
        return std::unexpected("cannot read a line: the file is closed");
    auto* const reader = found->second.reader.get();
    if (reader == nullptr)
        return std::unexpected("cannot read a line: the file was not opened to be read");

    // A file can have grown since its end was reached.
    reader->clear();
    auto line = std::string {};
    std::getline(*reader, line);
    if (reader->bad())
        return std::unexpected("cannot read a line: the system reports an error");
    if (reader->fail())
        return std::nullopt;
    if (!isValidUtf8(line))
        return std::unexpected("cannot read a line: it is not UTF-8");
    return line;
}

std::expected<std::size_t, std::string> Files::read(Handle handle, std::span<char> into)
{
    auto const found = _open.find(handle);
    if (found == _open.end())
        return std::unexpected("cannot read: the file is closed");
    auto* const reader = found->second.reader.get();
    if (reader == nullptr)
        return std::unexpected("cannot read: the file was not opened to be read");
    // A file can have grown since its end was reached.
    reader->clear();
    reader->read(into.data(), static_cast<std::streamsize>(into.size()));
    if (reader->bad())
        return std::unexpected("cannot read: the system reports an error");
    return static_cast<std::size_t>(reader->gcount());
}

std::expected<void, std::string> Files::write(Handle handle, std::string_view bytes)
{
    auto const found = _open.find(handle);
    if (found == _open.end())
        return std::unexpected("cannot write: the file is closed");
    auto* const writer = found->second.writer.get();
    if (writer == nullptr)
        return std::unexpected("cannot write: the file was not opened to be written");
    writer->write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    // Otherwise nobody would learn that the disk is full.
    writer->flush();
    if (!*writer)
        return std::unexpected("cannot write: the system reports an error");
    return {};
}

std::expected<std::string, std::string> Files::readAll(std::string_view path) const
{
    constexpr auto Action = std::string_view { "read" };
    auto const place = placeOf(Action, path);
    if (!place)
        return std::unexpected(place.error());
    // FileSystem::readFile() takes a directory for an empty file.
    auto const reader = _dependencies.files.openRead(*place);
    if (!reader)
        return std::unexpected(failure(Action, path, reader.error()));

    auto content = std::string {};
    while (**reader)
    {
        auto const size = content.size();
        content.resize(size + ChunkSize);
        (*reader)->read(&content[size], static_cast<std::streamsize>(ChunkSize));
        content.resize(size + static_cast<std::size_t>((*reader)->gcount()));
    }
    if ((*reader)->bad())
        return std::unexpected(failure(Action, path, "the system reports an error"));
    if (!isValidUtf8(content))
        return std::unexpected(failure(Action, path, "it is not UTF-8"));
    return content;
}

std::expected<void, std::string> Files::writeAll(std::string_view path, std::string_view content) const
{
    return placeOf("write", path)
        .and_then([&](fs::path const& place) { return _dependencies.files.writeFile(place, content); })
        .transform_error(toValidUtf8);
}

std::expected<void, std::string> Files::appendAll(std::string_view path, std::string_view content) const
{
    return placeOf("write", path)
        .and_then([&](fs::path const& place) { return _dependencies.files.appendFile(place, content); })
        .transform_error(toValidUtf8);
}

std::expected<int64_t, std::string> Files::size(std::string_view path) const
{
    constexpr auto Action = std::string_view { "get the size of" };
    auto const place = placeOf(Action, path);
    if (!place)
        return std::unexpected(place.error());
    if (_dependencies.files.isDirectory(*place))
        return std::unexpected(failure(Action, path, "it is a directory"));
    return _dependencies.files.fileSize(*place)
        .transform([](std::uintmax_t size) { return static_cast<int64_t>(size); })
        .transform_error(toValidUtf8);
}

bool Files::exists(std::string_view path) const
{
    auto const written = toSystemPath(path);
    if (!written)
        return false;
    auto const place = fromDirectory(*written);
    return place && _dependencies.files.exists(*place);
}

std::expected<void, std::string> Files::remove(std::string_view path) const
{
    auto const written = toSystemPath(path);
    if (!written)
        return {};
    auto const place = fromDirectory(*written);
    if (!place)
        return std::unexpected(failure("remove", path, place.error()));
    // With a separator at its end, a link stands for the directory it leads to, which some systems then
    // remove.
    auto const withoutEnd = place->parent_path();
    auto const isLink = !place->has_filename() && _dependencies.files.isSymlink(withoutEnd)
                        && _dependencies.files.isDirectory(withoutEnd);
    auto const removed = _dependencies.files.remove(isLink ? withoutEnd : *place);
    if (removed || leadsThroughFile(_dependencies.files, *place))
        return {};
    return std::unexpected(toValidUtf8(removed.error()));
}

std::span<Files::Mode const> Files::modes()
{
    using core::platform::FileSystem;
    using core::platform::WriteMode;

    static constexpr auto ToRead = [](auto stream) {
        return OpenFile { .reader = std::move(stream), .writer = nullptr };
    };
    static constexpr auto ToWrite = [](auto stream) {
        return OpenFile { .reader = nullptr, .writer = std::move(stream) };
    };
    static constexpr auto All = std::array {
        Mode { .name = "r",
               .open = [](FileSystem const& files,
                          fs::path const& path) { return files.openRead(path).transform(ToRead); } },
        Mode { .name = "w",
               .open =
                   [](FileSystem const& files, fs::path const& path) {
                       return files.openWrite(path, WriteMode::Truncate).transform(ToWrite);
                   } },
        Mode { .name = "a",
               .open =
                   [](FileSystem const& files, fs::path const& path) {
                       return files.openWrite(path, WriteMode::Append).transform(ToWrite);
                   } },
        Mode { .name = "rw",
               .open = [](FileSystem const& files,
                          fs::path const& path) { return files.openReadWrite(path).transform(ToRead); } },
    };
    return All;
}

std::expected<FileInfo, std::error_code> Files::describe(fs::path const& path,
                                                         std::string name,
                                                         std::string absolutePath) const
{
    return _dependencies.entries.read(path).transform([&](EntryStatus const& status) {
        return FileInfo {
            .name = std::move(name),
            .size = status.size,
            .mode = status.mode,
            .mtime = dateTimeFromEpoch(status.mtime),
            .isDir = status.isDir,
            .isSymlink = status.isSymlink,
            .target = fromSystemPath(status.target),
            .path = std::move(absolutePath),
        };
    });
}

std::expected<fs::path, std::string> Files::fromDirectory(fs::path const& path) const
{
    if (path.empty() || path.is_absolute() || path.has_root_directory())
        return path;
    return currentDirectory(_dependencies.directory).transform([&](fs::path const& directory) {
        return isWhereFilesStart(_dependencies.files, directory) ? path : directory / path;
    });
}

std::expected<fs::path, std::string> Files::placeOf(std::string_view action, std::string_view path) const
{
    return systemPath(action, path).and_then([&](fs::path const& it) {
        return fromDirectory(it).transform_error(
            [&](std::string const& reason) { return failure(action, path, reason); });
    });
}

std::expected<std::string, std::string> Files::absolute(fs::path const& path) const
{
    auto const style = _dependencies.pathStyle;
    auto result = fromSystemPath(path);
    if (!pathIsAbsolute(style, result))
    {
        auto const start = currentDirectory(_dependencies.directory);
        if (!start)
            return std::unexpected(start.error());
        result = pathJoin(style, fromSystemPath(*start), result);
    }
    // Behind a symbolic link, `..` leads elsewhere than the text says. Windows goes by the text itself.
    if (style == PathStyle::Posix && result.contains(".."))
        return result;
    return pathNormalize(style, result);
}

} // namespace endo::runtime::natives
