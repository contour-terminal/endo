// SPDX-License-Identifier: Apache-2.0
#include <lsp/Workspace.hpp>

#include <core/Utf8Path.hpp>

#include <algorithm>
#include <cstddef>
#include <ranges>
#include <string_view>
#include <utility>

#include <frontend/check/FileKind.hpp>

namespace endo::lsp
{

namespace
{
    /// Somebody can open a home directory, or the root. Then the search ends early.
    constexpr auto MaxFolders = std::size_t { 20'000 };
    constexpr auto MaxFiles = std::size_t { 5'000 };

    /// Folders that have no source of their own. Those with a dot in front do not either.
    constexpr auto SkippedFolder = std::string_view { "node_modules" };

    using Entry = core::platform::FileSystem::DirectoryEntry;

    [[nodiscard]] bool isSource(Entry const& entry)
    {
        return !entry.isDirectory && core::pathToUtf8(entry.path).ends_with(frontend::EndoExtension);
    }

    [[nodiscard]] bool isSearched(Entry const& entry)
    {
        auto const name = core::pathToUtf8(entry.path.filename());
        // A link could lead back to a folder around it.
        return entry.isDirectory && !entry.isSymlink && !name.starts_with('.') && name != SkippedFolder;
    }
} // namespace

void Workspace::setFolders(std::vector<std::filesystem::path> const& folders)
{
    _folders = folders | std::views::transform([this](auto const& each) { return _modules.canonical(each); })
               | std::ranges::to<std::vector>();
    filesChanged();
}

void Workspace::filesChanged()
{
    _listing.reset();
    _texts.clear();
    _analyses.clear();
}

void Workspace::textChanged(std::filesystem::path const& path)
{
    std::erase_if(_analyses, [&](auto const& each) {
        return each.first == path
               || std::ranges::contains(each.second.modules().modules, path, &frontend::ImportedModule::path);
    });
}

Workspace::Listing const& Workspace::listing()
{
    if (_listing)
        return *_listing;
    auto found = Listing {};
    auto open = _folders;
    auto count = std::size_t { 0 };
    while (!open.empty())
    {
        auto const folder = std::move(open.back());
        open.pop_back();
        if (++count > MaxFolders || found.files.size() > MaxFiles)
        {
            found.isComplete = false;
            break;
        }
        // What cannot be read has nothing that the user could change.
        auto const entries = _files.listDirectory(folder);
        if (!entries)
            continue;
        for (auto const& entry: *entries)
        {
            if (isSource(entry))
                found.files.push_back(_modules.canonical(entry.path));
            else if (isSearched(entry))
                open.push_back(entry.path);
        }
    }
    // One folder can be in another one, and a link can lead to another file.
    std::ranges::sort(found.files);
    auto const repeated = std::ranges::unique(found.files);
    found.files.erase(repeated.begin(), repeated.end());
    return _listing.emplace(std::move(found));
}

bool Workspace::isInFolder(std::filesystem::path const& path) const
{
    return std::ranges::any_of(_folders, [&](std::filesystem::path const& folder) {
        return std::ranges::mismatch(folder, path).in1 == folder.end();
    });
}

std::vector<std::filesystem::path> Workspace::filesWith(std::filesystem::path const& path)
{
    if (isInFolder(path))
        return listing().files;
    auto const entries = _files.listDirectory(path.parent_path());
    if (!entries)
        return {};
    auto result = *entries | std::views::filter(isSource) | std::views::transform([this](Entry const& entry) {
        return _modules.canonical(entry.path);
    }) | std::ranges::to<std::vector>();
    std::ranges::sort(result);
    return result;
}

std::vector<std::filesystem::path> const& Workspace::files()
{
    return listing().files;
}

bool Workspace::covers(std::filesystem::path const& path)
{
    return isInFolder(path) && listing().isComplete;
}

std::string const& Workspace::textOf(std::filesystem::path const& path)
{
    auto const [found, isNew] = _texts.try_emplace(path);
    if (isNew)
        found->second = _files.readFile(path).value_or(std::string {});
    return found->second;
}

frontend::Analysis const& Workspace::analysisOf(std::filesystem::path const& path)
{
    auto const found = _analyses.find(path);
    return found != _analyses.end()
               ? found->second
               : _analyses.emplace(path, _analyzer.analyze(path, textOf(path))).first->second;
}

} // namespace endo::lsp
