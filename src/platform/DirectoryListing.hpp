// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/platform/FileSystem.hpp>

#include <expected>
#include <filesystem>
#include <string>
#include <vector>

namespace endo::platform
{

/// An entry of a directory and its name.
struct NamedEntry
{
    std::string name; ///< As the system gives it; on POSIX it need not be UTF-8.
    core::platform::FileSystem::DirectoryEntry entry; ///< The entry.
};

/// Lists a directory in the order in which the language shows it, as the function `ls` and the command `ls`
/// do.
/// @param files Where to look.
/// @param directory The directory.
/// @return All entries, hidden ones too, but not `.` and `..`, sorted by the bytes of their names; or why it
///         cannot be read.
[[nodiscard]] std::expected<std::vector<NamedEntry>, std::string> listByName(
    core::platform::FileSystem const& files, std::filesystem::path const& directory);

} // namespace endo::platform
