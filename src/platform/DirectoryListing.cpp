// SPDX-License-Identifier: Apache-2.0
#include <core/Utf8Path.hpp>

#include <algorithm>
#include <utility>

#include <platform/DirectoryListing.hpp>

namespace endo::platform
{

std::expected<std::vector<NamedEntry>, std::string> listByName(core::platform::FileSystem const& files,
                                                               std::filesystem::path const& directory)
{
    auto entries = files.listDirectory(directory);
    if (!entries)
        return std::unexpected(std::move(entries.error()));
    auto result = std::vector<NamedEntry> {};
    result.reserve(entries->size());
    for (auto& entry: *entries)
        result.push_back({ .name = core::pathToUtf8(entry.path.filename()), .entry = std::move(entry) });
    std::ranges::sort(result, {}, &NamedEntry::name);
    return result;
}

} // namespace endo::platform
