// SPDX-License-Identifier: Apache-2.0
#include <core/Utf8Path.hpp>
#include <core/platform/FileSystem.hpp>
#include <core/platform/PathUtils.hpp>

#include <algorithm>
#include <array>
#include <format>
#include <iterator>
#include <ranges>
#include <span>
#include <utility>

#include <frontend/check/FileKind.hpp>
#include <frontend/check/Modules.hpp>
#include <frontend/syntax/Table.hpp>
#include <frontend/syntax/TokenCursor.hpp>

namespace endo::frontend
{

namespace
{
    /// What to say about a file that is no module.
    struct NoModuleText
    {
        typedtree::FileKind kind; ///< What it is instead.
        std::string_view message; ///< The message, with a `{}` for the name.
    };

    constexpr auto NoModuleTexts = std::to_array<NoModuleText>({
        { .kind = typedtree::FileKind::Script, .message = "'{}' is a script and cannot be imported" },
        { .kind = typedtree::FileKind::Session, .message = "'{}' is a session file and cannot be imported" },
    });

    /// @return The name by which a program imports a file, `Tools.Text` for `Tools/Text.endo`.
    [[nodiscard]] std::string moduleNameOf(std::filesystem::path const& file)
    {
        auto name = pathForMessage(file);
        if (name.ends_with(EndoExtension))
            name.resize(name.size() - EndoExtension.size());
        std::ranges::replace(name, '/', '.');
        return name;
    }

    /// @param kind What the file is; no module.
    [[nodiscard]] ImportError noModule(std::filesystem::path const& file, typedtree::FileKind kind)
    {
        auto const rows = std::span { NoModuleTexts };
        auto const row = std::ranges::find(rows, kind, &NoModuleText::kind);
        auto const pattern = row != rows.end() ? row->message : std::string_view { "'{}' is no module" };
        return { .message = syntax::filled(pattern, moduleNameOf(file)),
                 .searched = {},
                 .hint = "put what both files need into a module, a file with a name such as 'Tools.endo'" };
    }

    /// @return What to do if a file has the wrong spelling in the import or on the disk.
    [[nodiscard]] std::string spellingHint(std::filesystem::path const& actual,
                                           std::filesystem::path const& wanted)
    {
        auto const name = moduleNameOf(actual);
        if (syntax::isCapitalized(name))
            return std::format("there is '{}', write: import {}", pathForMessage(actual), name);
        return std::format("rename '{}' to '{}'", pathForMessage(actual), pathForMessage(wanted));
    }
} // namespace

std::string pathForMessage(std::filesystem::path const& path)
{
    return core::platform::normalizePath(core::pathToUtf8(path));
}

FileModuleSource::FileModuleSource(core::platform::FileSystem const& fs,
                                   std::vector<std::filesystem::path> searchPaths):
    _fs { fs }, _searchPaths { std::move(searchPaths) }
{
    for (auto& folder: _searchPaths)
        folder = canonical(folder);
}

std::filesystem::path FileModuleSource::canonical(std::filesystem::path const& path) const
{
    return _fs.weaklyCanonical(_fs.currentPath() / path);
}

std::expected<LoadedModule, ImportError> FileModuleSource::load(std::string_view moduleName,
                                                                std::filesystem::path const& importer)
{
    auto relative = std::string { moduleName };
    std::ranges::replace(relative, '.', '/');
    auto const stem = core::pathFromUtf8(relative);
    auto const file = core::pathFromUtf8(relative + std::string { EndoExtension });
    if (!stem || !file)
        return std::unexpected { ImportError {
            .message = std::format("there is no module '{}'", moduleName), .searched = {}, .hint = {} } };

    auto const bases = basesFor(importer);
    for (auto const& base: bases)
    {
        auto const presence = look(base.folder, *file);
        if (!presence)
            return std::unexpected { presence.error() };
        if (*presence == Presence::Missing)
            continue;

        auto const path = base.folder / *file;
        if (auto const kind = fileKindOf(path); kind != typedtree::FileKind::Module)
            return std::unexpected { noModule(*file, kind) };
        auto source = _fs.readFile(path);
        if (!source)
            return std::unexpected { ImportError {
                .message = std::format("cannot read '{}': {}", pathForMessage(path), source.error()),
                .searched = {},
                .hint = {} } };
        return LoadedModule { .name = std::string { moduleName },
                              .path = canonical(path),
                              .place = base.place,
                              .source = *std::move(source) };
    }

    // A script can have a name without an extension.
    for (auto const& base: bases)
        if (look(base.folder, *stem) == Presence::Present)
            return std::unexpected { noModule(*stem, fileKindOf(base.folder / *stem)) };
    return std::unexpected { missing(moduleName, bases, *file) };
}

/// @return The folders to look in, each one once.
std::vector<FileModuleSource::Base> FileModuleSource::basesFor(std::filesystem::path const& importer) const
{
    // The prompt has no file; it stands for the current folder.
    auto const file = canonical(importer);
    auto bases = std::vector<Base> {};
    bases.push_back({ .folder = importer.has_filename() ? file.parent_path() : file,
                      .place = ModulePlace::NextToImporter });
    for (auto const& folder: _searchPaths)
        if (!std::ranges::contains(bases, folder, &Base::folder))
            bases.push_back({ .folder = folder, .place = ModulePlace::SearchPath });
    return bases;
}

/// @return The names in a folder, as they are spelled on the disk.
FileModuleSource::Listing const& FileModuleSource::listingOf(std::filesystem::path const& folder)
{
    if (auto const known = _listings.find(folder); known != _listings.end())
        return known->second;
    auto listing = _fs.listDirectory(folder).transform(
        [](std::vector<core::platform::FileSystem::DirectoryEntry> const& entries) {
            auto names = std::set<std::string, std::less<>> {};
            for (auto const& entry: entries)
                names.insert(core::pathToUtf8(entry.path.filename()));
            return names;
        });
    return _listings.emplace(folder, std::move(listing)).first->second;
}

/// Looks for a file by its exact name.
/// @param folder A folder to look in.
/// @param file The path of the file from there.
/// @return Whether it is there, or why that is not known.
std::expected<FileModuleSource::Presence, ImportError> FileModuleSource::look(
    std::filesystem::path const& folder, std::filesystem::path const& file)
{
    if (!_fs.isRegularFile(folder / file))
        return Presence::Missing;
    // The file system may ignore case, so each part has to be among the names that a listing shows.
    auto current = folder;
    for (auto const& part: file)
    {
        auto const& listing = listingOf(current);
        if (!listing)
            return std::unexpected { ImportError {
                .message =
                    std::format("cannot read the folder '{}': {}", pathForMessage(current), listing.error()),
                .searched = {},
                .hint = {} } };
        if (!listing->contains(core::pathToUtf8(part)))
            return Presence::Missing;
        current /= part;
    }
    return Presence::Present;
}

/// Looks for a file without regard to case.
/// @param folder A folder to look in.
/// @param file The path of the file from there.
/// @return The paths of all such files from there, as they are spelled on the disk.
std::vector<std::filesystem::path> FileModuleSource::otherSpellings(std::filesystem::path const& folder,
                                                                    std::filesystem::path const& file)
{
    auto found = std::vector<std::filesystem::path> { {} };
    for (auto const& part: file)
    {
        auto const wanted = core::pathToUtf8(part);
        auto next = std::vector<std::filesystem::path> {};
        for (auto const& parent: found)
            if (auto const& listing = listingOf(parent.empty() ? folder : folder / parent); listing)
                for (auto const& name: *listing)
                    if (core::platform::equalsCaseInsensitive(name, wanted))
                        next.push_back(parent / core::pathFromTrustedUtf8(name));
        found = std::move(next);
    }
    std::erase_if(found, [&](auto const& path) { return !_fs.isRegularFile(folder / path); });
    return found;
}

/// @return The error for a module that is in none of the folders.
ImportError FileModuleSource::missing(std::string_view moduleName,
                                      std::vector<Base> const& bases,
                                      std::filesystem::path const& file)
{
    auto error = ImportError { .message = std::format("there is no module '{}'", moduleName),
                               .searched = {},
                               .hint = {} };
    std::ranges::transform(
        bases, std::back_inserter(error.searched), [&](Base const& base) { return base.folder / file; });

    for (auto const& base: bases)
        for (auto const& actual: otherSpellings(base.folder, file))
        {
            if (auto const kind = fileKindOf(base.folder / actual); kind != typedtree::FileKind::Module)
                return noModule(actual, kind);
            error.hint = spellingHint(actual, file);
            return error;
        }
    if (!syntax::isCapitalized(moduleName))
        error.hint = "the name of a module starts with a capital letter";
    return error;
}

} // namespace endo::frontend
