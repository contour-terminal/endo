// SPDX-License-Identifier: Apache-2.0
#include <core/Utf8Path.hpp>
#include <core/platform/FileSystem.hpp>
#include <core/platform/PathUtils.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <iterator>
#include <ranges>
#include <span>
#include <utility>

#include <frontend/check/FileKind.hpp>
#include <frontend/check/Modules.hpp>
#include <frontend/check/Signatures.hpp>
#include <frontend/syntax/Table.hpp>
#include <frontend/syntax/TokenCursor.hpp>
#include <libunicode/normalization.h>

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

    [[nodiscard]] bool isAscii(std::string_view text) noexcept
    {
        return std::ranges::all_of(
            text, [](char character) { return static_cast<unsigned char>(character) < 0b1000'0000; });
    }

    /// @param text The name of a file.
    /// @return The name with accents joined to their letters, as far as Unicode has such characters. File
    ///         systems store either form, and the user sees no difference.
    [[nodiscard]] std::string composed(std::string_view text)
    {
        // The names of files are shorter, and the time grows faster than the length.
        constexpr auto MaxLength = std::size_t { 1024 };
        if (isAscii(text) || text.size() > MaxLength)
            return std::string { text };
        return unicode::to_nfc(text);
    }

    /// @return The path of a file with the extension of modules in place of its own.
    [[nodiscard]] std::filesystem::path withEndoExtension(std::filesystem::path file)
    {
        file.replace_extension(EndoExtension);
        return file;
    }

    /// @param actual A file with a name like that of a module, but in another spelling.
    /// @param wanted The file that the import asks for.
    /// @return What to write in the program, or how to rename the file if no program can import it.
    [[nodiscard]] std::string spellingHint(std::filesystem::path const& actual,
                                           std::filesystem::path const& wanted)
    {
        auto const renamed = withEndoExtension(actual);
        auto const name = moduleNameOf(renamed);
        auto const canBeImported = syntax::isCapitalized(name);
        if (canBeImported && renamed == actual)
            return std::format("there is '{}', write: import {}", pathForMessage(actual), name);
        return std::format(
            "rename '{}' to '{}'", pathForMessage(actual), pathForMessage(canBeImported ? renamed : wanted));
    }
} // namespace

std::string pathForMessage(std::filesystem::path const& path)
{
    return core::platform::normalizePath(core::pathToUtf8(path));
}

bool knowsEffects(ModuleInterface const& module)
{
    return std::ranges::all_of(module.values | std::views::values, [](ModuleValue const& value) {
        return value.type.has_value() && value.effects.has_value();
    });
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
    relative += EndoExtension;
    auto const file = core::pathFromUtf8(relative);
    if (!file)
        return std::unexpected { ImportError {
            .message = std::format("there is no module '{}'", moduleName), .searched = {}, .hint = {} } };

    auto const bases = basesFor(importer);
    for (auto const& base: bases)
    {
        auto const found = look(base.folder, *file);
        if (!found)
            return std::unexpected { found.error() };
        if (!*found)
            continue;

        auto location = base.folder / **found;
        if (auto const kind = fileKindOf(location); kind != typedtree::FileKind::Module)
            return std::unexpected { noModule(*file, kind) };
        auto source = _fs.readFile(location);
        if (!source)
            return std::unexpected { ImportError {
                .message = std::format("cannot read '{}': {}", pathForMessage(location), source.error()),
                .searched = {},
                .hint = {} } };
        auto interfaceFile = location;
        interfaceFile.replace_extension(InterfaceExtension);
        // One that `endo check --signatures` has written is meant to be there.
        auto const isForeign = _fs.isRegularFile(interfaceFile)
                               && !hasSignatureHeader(_fs.readFile(interfaceFile).value_or(std::string {}));
        auto interfaceName = isForeign ? core::pathToUtf8(interfaceFile.filename()) : std::string {};
        return LoadedModule { .name = std::string { moduleName },
                              .path = canonical(location),
                              .place = base.place,
                              .source = *std::move(source),
                              .location = std::move(location),
                              .interfaceFile = std::move(interfaceName) };
    }
    return std::unexpected { missing(moduleName, bases, *file) };
}

std::vector<std::string> FileModuleSource::namesIn(std::string_view folder,
                                                   std::filesystem::path const& importer)
{
    // An empty part would make another folder of it: `.` is the root of the file system.
    auto const areNames = std::ranges::all_of(folder | std::views::split('.'), [](auto const& part) {
        auto const name = std::string_view { part };
        return !name.empty() && syntax::isNameText(name);
    });
    if (!folder.empty() && !areNames)
        return {};
    auto relative = std::string { folder };
    std::ranges::replace(relative, '.', '/');
    auto const below = core::pathFromUtf8(relative);
    if (!below)
        return {};
    auto names = std::set<std::string> {};
    for (auto const& base: basesFor(importer))
    {
        auto const place = below->empty() ? base.folder : base.folder / *below;
        auto const& listing = listingOf(place);
        if (!listing)
            continue;
        for (auto const& stored: listing->exact)
        {
            auto name = std::string_view { stored };
            auto const isFile = name.ends_with(EndoExtension);
            if (isFile)
                name.remove_suffix(EndoExtension.size());
            if (syntax::isCapitalized(name) && syntax::isNameText(name)
                && (isFile || _fs.isDirectory(place / core::pathFromTrustedUtf8(stored))))
                names.emplace(name);
        }
    }
    return { names.begin(), names.end() };
}

/// @return The folders to look in, each one once.
std::vector<FileModuleSource::Base> FileModuleSource::basesFor(std::filesystem::path const& importer) const
{
    auto bases = std::vector<Base> {};
    auto const add = [&](std::filesystem::path folder, ModulePlace place) {
        if (!std::ranges::contains(bases, folder, &Base::folder))
            bases.push_back({ .folder = std::move(folder), .place = place });
    };
    auto const folder = canonical(importer.parent_path());
    // The author of a linked file sees the real one, so an unrelated file next to the link must not win.
    if (auto const real = canonical(importer).parent_path(); importer.has_filename() && real != folder)
        add(real, ModulePlace::NextToRealFile);
    add(folder, ModulePlace::NextToImporter);
    for (auto const& searchPath: _searchPaths)
        add(searchPath, ModulePlace::SearchPath);
    return bases;
}

/// @return The names in a folder, as they are spelled on the disk.
FileModuleSource::Listing const& FileModuleSource::listingOf(std::filesystem::path const& folder)
{
    if (auto const known = _listings.find(folder); known != _listings.end())
        return known->second;
    auto listing = _fs.listDirectory(folder).transform(
        [](std::vector<core::platform::FileSystem::DirectoryEntry> const& entries) {
            auto names = Names {};
            for (auto const& entry: entries)
            {
                auto name = core::pathToUtf8(entry.path.filename());
                if (!isAscii(name))
                    names.composed.emplace(composed(name), name);
                names.exact.insert(std::move(name));
            }
            return names;
        });
    return _listings.emplace(folder, std::move(listing)).first->second;
}

/// Looks for a file by its name. Only the form in which accents are stored makes no difference.
/// @param folder A folder to look in.
/// @param file The path of the file from there.
/// @return The path from there as it is stored, nothing if it is not there, or why that is not known.
std::expected<std::optional<std::filesystem::path>, ImportError> FileModuleSource::look(
    std::filesystem::path const& folder, std::filesystem::path const& file)
{
    auto const isThere = _fs.isRegularFile(folder / file);
    if (!isThere && isAscii(core::pathToUtf8(file)))
        return std::nullopt;

    // The file system may ignore case, so each part has to be among the names that a listing shows.
    auto stored = std::filesystem::path {};
    for (auto const& part: file)
    {
        auto const current = stored.empty() ? folder : folder / stored;
        auto const& listing = listingOf(current);
        if (!listing && isThere)
            return std::unexpected { ImportError {
                .message =
                    std::format("cannot read the folder '{}': {}", pathForMessage(current), listing.error()),
                .searched = {},
                .hint = {} } };
        if (!listing)
            return std::nullopt;

        auto const name = core::pathToUtf8(part);
        if (listing->exact.contains(name))
        {
            stored /= part;
            continue;
        }
        auto const other = listing->composed.find(composed(name));
        if (other == listing->composed.end())
            return std::nullopt;
        stored /= core::pathFromTrustedUtf8(other->second);
    }
    if (!_fs.isRegularFile(folder / stored))
        return std::nullopt;
    return stored;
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
        auto const wanted = composed(core::pathToUtf8(part));
        auto next = std::vector<std::filesystem::path> {};
        for (auto const& parent: found)
            if (auto const& listing = listingOf(parent.empty() ? folder : folder / parent); listing)
                for (auto const& name: listing->exact)
                    if (core::platform::equalsCaseInsensitive(composed(name), wanted))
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
            auto const renamed = withEndoExtension(actual);
            if (auto const kind = fileKindOf(base.folder / renamed); kind != typedtree::FileKind::Module)
                return noModule(renamed, kind);
            error.hint = spellingHint(actual, file);
            return error;
        }

    auto const stem = std::filesystem::path { file }.replace_extension();
    for (auto const& base: bases)
        if (look(base.folder, stem).value_or(std::nullopt))
        {
            error.message = std::format("'{}' is no '.endo' file and cannot be imported", moduleName);
            error.hint = "a module is a file with a name such as 'Tools.endo'";
            return error;
        }
    if (!syntax::isCapitalized(moduleName))
        error.hint = "the name of a module starts with a capital letter";
    return error;
}

} // namespace endo::frontend
