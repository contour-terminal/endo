// SPDX-License-Identifier: Apache-2.0
#include <shell/ModuleFolders.hpp>

#include <core/platform/UserPaths.hpp>

#include <utility>

#include <platform/InstallPaths.hpp>

namespace endo
{

std::filesystem::path shippedModuleFolder()
{
    return platform::resolveDataDir("strict/stdlib");
}

std::vector<std::filesystem::path> moduleFolders(std::vector<std::filesystem::path> first,
                                                 core::Environment const& environment,
                                                 std::filesystem::path const& shipped)
{
    auto folders = std::move(first);
    // With an empty HOME it would be a folder below the working directory, where anybody can put a module.
    if (auto const config = core::platform::configHome(environment); config && config->has_root_directory())
        folders.push_back(*config / "endo" / "modules");
    if (!shipped.empty())
        folders.push_back(shipped);
    return folders;
}

} // namespace endo
