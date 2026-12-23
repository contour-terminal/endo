// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <set>
#include <string>
#include <utility>

#include <frontend/KeptModules.hpp>

namespace endo::frontend
{

std::expected<LoadedModule, ImportError> KeptModules::load(std::string_view moduleName,
                                                           std::filesystem::path const& importer)
{
    // The folder counts and not how it is written: a relative path means another one after a `cd`. Links in
    // the name of the file stay, since they matter to where a module is looked for.
    auto import = Import { moduleName, _source.canonical(importer.parent_path()) / importer.filename() };
    if (auto const known = _kept.find(import); known != _kept.end())
        return known->second;
    return _kept.emplace(std::move(import), _source.load(moduleName, importer)).first->second;
}

std::filesystem::path KeptModules::canonical(std::filesystem::path const& path) const
{
    return _source.canonical(path);
}

std::vector<std::string> KeptModules::namesIn(std::string_view folder, std::filesystem::path const& importer)
{
    return _source.namesIn(folder, importer);
}

void KeptModules::filesChanged()
{
    _kept.clear();
    _source.filesChanged();
}

void KeptModules::textChanged(std::filesystem::path const& path)
{
    auto const file = _source.canonical(path);
    std::erase_if(_kept, [&](auto const& entry) { return entry.second && entry.second->path == file; });
}

void KeptModules::filesChanged(std::span<std::filesystem::path const> paths)
{
    if (paths.empty())
        return;
    auto changed = std::set<std::filesystem::path> {};
    // A link can lead to another file now, and what it led to before is not known here.
    auto isLink = false;
    for (auto const& path: paths)
    {
        auto file = _source.canonical(path);
        isLink = isLink || file != path.lexically_normal();
        changed.insert(std::move(file));
    }
    auto known = std::set<std::filesystem::path> {};
    std::erase_if(_kept, [&](auto const& entry) {
        auto const& module = entry.second;
        if (!module || !changed.contains(module->path))
            return false;
        known.insert(module->path);
        return true;
    });
    if (isLink || known.size() < changed.size())
        _kept.clear();
    _source.filesChanged();
}

} // namespace endo::frontend
