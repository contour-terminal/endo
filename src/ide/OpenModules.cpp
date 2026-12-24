// SPDX-License-Identifier: Apache-2.0
#include <utility>

#include <ide/OpenModules.hpp>

namespace endo::ide
{

using namespace frontend;

void OpenModules::set(std::filesystem::path const& path, std::string text)
{
    _texts.insert_or_assign(_files.canonical(path), std::move(text));
}

void OpenModules::remove(std::filesystem::path const& path)
{
    _texts.erase(_files.canonical(path));
}

std::expected<LoadedModule, ImportError> OpenModules::load(std::string_view moduleName,
                                                           std::filesystem::path const& importer)
{
    return _files.load(moduleName, importer).transform([this](LoadedModule module) {
        if (auto const open = _texts.find(module.path); open != _texts.end())
            module.source = open->second;
        return module;
    });
}

std::filesystem::path OpenModules::canonical(std::filesystem::path const& path) const
{
    return _files.canonical(path);
}

std::vector<std::string> OpenModules::namesIn(std::string_view folder, std::filesystem::path const& importer)
{
    return _files.namesIn(folder, importer);
}

void OpenModules::forgetFiles()
{
    _files.forgetFiles();
}

} // namespace endo::ide
