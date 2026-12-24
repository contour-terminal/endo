// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/platform/FileSystem.hpp>

#include <cstdint>
#include <expected>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

/// @file SourceFolder.hpp
/// Finds the files with Endo source in a folder, for the commands that take folders.

namespace endo
{

/// Which folders below the first one are searched.
enum class SearchedFolders : uint8_t
{
    All,    ///< Every one.
    Source, ///< Those with files that people write: none that is hidden or named `build` or `node_modules`.
};

/// What is in a folder.
struct SourceFiles
{
    std::vector<std::filesystem::path> files; ///< The files with Endo source, in order.
    /// Links to such files and to folders outside of the folder, in order. Nothing behind them is in `files`.
    std::vector<std::filesystem::path> leadingOut;
};

/// Why a folder has no list of its files.
struct FolderError
{
    std::filesystem::path folder; ///< The folder that cannot be read.
    std::string message;          ///< Why.
};

/// Finds the files with Endo source in a folder and below. It never leaves the folder: a link to a file in it
/// counts as a file, one that leads out is only named, and links to folders are not followed.
/// @param fs Where the folder is.
/// @param root The folder. It can be a link itself.
/// @param searched Which folders below it are searched.
/// @return The files, or which folder cannot be read.
[[nodiscard]] std::expected<SourceFiles, FolderError> findSourceFiles(core::platform::FileSystem const& fs,
                                                                      std::filesystem::path const& root,
                                                                      SearchedFolders searched);

/// @param link One of SourceFiles::leadingOut.
/// @param verb What the command does with files, as `format`.
/// @return A line that says that the link was passed over, with its line feed.
[[nodiscard]] std::string leadsOutMessage(std::filesystem::path const& link, std::string_view verb);

} // namespace endo
