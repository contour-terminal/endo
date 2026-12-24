// SPDX-License-Identifier: Apache-2.0
#include "SourceFolder.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <utility>

#include <frontend/check/FileKind.hpp>
#include <frontend/check/Modules.hpp>

namespace endo
{

namespace
{
    /// Folders with files that other programs made. Hidden folders are left out too.
    constexpr auto SkippedFolders = std::to_array<std::string_view>({ "build", "node_modules" });

    /// @return Whether a folder has files that people write.
    [[nodiscard]] bool isSource(std::filesystem::path const& folder)
    {
        auto const name = frontend::pathForMessage(folder.filename());
        return !name.starts_with('.') && !std::ranges::contains(SkippedFolders, name);
    }

    /// @param path A path without links.
    /// @param folder The same.
    /// @return Whether the path is that of the folder or of something below it.
    [[nodiscard]] bool isInside(std::filesystem::path const& path, std::filesystem::path const& folder)
    {
        return std::ranges::mismatch(folder, path).in1 == folder.end();
    }
} // namespace

std::expected<SourceFiles, FolderError> findSourceFiles(core::platform::FileSystem const& fs,
                                                        std::filesystem::path const& root,
                                                        SearchedFolders searched)
{
    auto const realRoot = fs.weaklyCanonical(root);
    auto found = SourceFiles {};
    auto folders = std::vector { root };
    while (!folders.empty())
    {
        auto const folder = std::move(folders.back());
        folders.pop_back();
        auto const entries = fs.listDirectory(folder);
        if (!entries)
            return std::unexpected { FolderError { .folder = folder, .message = entries.error() } };
        for (auto const& entry: *entries)
        {
            auto path = folder / entry.path.filename();
            auto const isFolder = fs.isDirectory(path);
            if (isFolder ? searched == SearchedFolders::Source && !isSource(path)
                         : path.extension() != frontend::EndoExtension || !fs.isRegularFile(path))
                continue;
            if (entry.isSymlink && !isInside(fs.weaklyCanonical(path), realRoot))
                found.leadingOut.push_back(std::move(path));
            else if (!isFolder)
                found.files.push_back(std::move(path));
            else if (!entry.isSymlink)
                folders.push_back(std::move(path));
        }
    }
    std::ranges::sort(found.files);
    std::ranges::sort(found.leadingOut);
    return found;
}

std::string leadsOutMessage(std::filesystem::path const& link, std::string_view verb)
{
    return std::format(
        "{} leads out of the folder: name it to {} it\n", frontend::pathForMessage(link), verb);
}

} // namespace endo
