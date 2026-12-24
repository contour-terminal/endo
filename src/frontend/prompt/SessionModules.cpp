// SPDX-License-Identifier: Apache-2.0
#include <core/platform/FileSystem.hpp>

#include <algorithm>
#include <cstddef>
#include <expected>
#include <format>
#include <functional>
#include <optional>
#include <ranges>
#include <string_view>
#include <utility>
#include <variant>

#include <frontend/check/Lowering.hpp>
#include <frontend/check/ModuleCheck.hpp>
#include <frontend/prompt/SessionModules.hpp>
#include <frontend/syntax/PromptLine.hpp>

namespace endo::frontend
{

namespace
{
    /// Finds what a typed line imports: in the module folders first, then in the working directory. What a
    /// module imports is looked for as in every file.
    class TypedLineSource final: public ModuleSource
    {
      public:
        /// @param files The file system; must outlive this object.
        /// @param folders The module folders.
        /// @param workingDirectory The working directory.
        TypedLineSource(core::platform::FileSystem const& files,
                        std::vector<std::filesystem::path> const& folders,
                        std::filesystem::path const& workingDirectory):
            _line { workingDirectory / "" },
            _places { placesOf(folders, workingDirectory) },
            _forLine { files, _places },
            _forModules { files, folders },
            _moduleFolders { folders | std::views::transform([&](auto const& folder) {
                                 return _forModules.canonical(folder);
                             })
                             | std::ranges::to<std::set>() }
        {
        }

        /// @return What stands for the path of the line.
        [[nodiscard]] std::filesystem::path const& line() const noexcept { return _line; }

        /// @return Whether a module was found in the working directory for the line itself.
        [[nodiscard]] bool isFromWorkingDirectory(std::filesystem::path const& module) const
        {
            return _fromWorkingDirectory.contains(module);
        }

        [[nodiscard]] std::expected<LoadedModule, ImportError> load(
            std::string_view moduleName, std::filesystem::path const& importer) override
        {
            if (importer != _line)
                return _forModules.load(moduleName, importer);
            auto loaded = _forLine.load(moduleName, _places.front() / "");
            if (!loaded)
                return loaded;
            // All of these places are search paths for the other source, or the first of them is the folder.
            auto const isFromModuleFolder = _moduleFolders.contains(folderOf(*loaded));
            loaded->place = isFromModuleFolder ? ModulePlace::SearchPath : ModulePlace::NextToImporter;
            if (!isFromModuleFolder)
                _fromWorkingDirectory.insert(loaded->path);
            return loaded;
        }

        [[nodiscard]] std::filesystem::path canonical(std::filesystem::path const& path) const override
        {
            return _forModules.canonical(path);
        }

        void forgetFiles() override
        {
            _forLine.forgetFiles();
            _forModules.forgetFiles();
        }

      private:
        [[nodiscard]] static std::vector<std::filesystem::path> placesOf(
            std::vector<std::filesystem::path> folders, std::filesystem::path const& workingDirectory)
        {
            folders.push_back(workingDirectory);
            return folders;
        }

        /// @return The folder in which the first part of the name of a module was found.
        [[nodiscard]] static std::filesystem::path folderOf(LoadedModule const& module)
        {
            auto folder = module.location.parent_path();
            for ([[maybe_unused]] auto const dot:
                 std::views::iota(std::ptrdiff_t { 0 }, std::ranges::count(module.name, '.')))
                folder = folder.parent_path();
            return folder;
        }

        std::filesystem::path _line;
        std::vector<std::filesystem::path> _places; ///< Where a line looks, in this order; not empty.
        FileModuleSource _forLine;
        FileModuleSource _forModules;
        std::set<std::filesystem::path> _moduleFolders; ///< The canonical paths.
        std::set<std::filesystem::path> _fromWorkingDirectory;
    };

    /// Notes what another source reads, or gives what was read before.
    class WatchedSource final: public ModuleSource
    {
      public:
        /// @param source Finds the modules; must outlive this object.
        /// @param known See SessionModules::load(); must outlive this object.
        WatchedSource(ModuleSource& source, ReadImports const* known): _source { source }, _known { known } {}

        /// @param importer The canonical path of a file.
        /// @param moduleName A module that was loaded for it.
        [[nodiscard]] LoadedModule const& foundFor(std::filesystem::path const& importer,
                                                   std::string const& moduleName) const
        {
            return *_found.at({ importer, moduleName });
        }

        /// @return What was read; the object has nothing of it any more.
        [[nodiscard]] ReadImports takeRead() { return std::move(_read); }

        [[nodiscard]] std::expected<LoadedModule, ImportError> load(
            std::string_view moduleName, std::filesystem::path const& importer) override
        {
            auto const key = std::pair { importer, std::string { moduleName } };
            auto const& entry =
                _read.modules
                    .insert_or_assign(key,
                                      _known == nullptr ? _source.load(moduleName, importer) : knownFor(key))
                    .first->second;
            if (entry)
                _found.insert_or_assign({ canonical(importer), key.second }, &*entry);
            return entry;
        }

        [[nodiscard]] std::filesystem::path canonical(std::filesystem::path const& path) const override
        {
            if (_known == nullptr)
                return _read.canonical.insert_or_assign(path, _source.canonical(path)).first->second;
            auto const known = _known->canonical.find(path);
            return known == _known->canonical.end() ? path : known->second;
        }

        void forgetFiles() override { _source.forgetFiles(); }

      private:
        [[nodiscard]] std::expected<LoadedModule, ImportError> knownFor(
            std::pair<std::filesystem::path, std::string> const& key) const
        {
            if (auto const known = _known->modules.find(key); known != _known->modules.end())
                return known->second;
            return std::unexpected { ImportError {
                .message = std::format("'{}' was not needed when the file was read", key.second),
                .searched = {},
                .hint = {} } };
        }

        ModuleSource& _source;
        ReadImports const* _known; ///< Can be null.
        mutable ReadImports _read; ///< canonical() notes what it finds.
        /// What is in there, by the canonical path of the importing file and the name.
        std::map<std::pair<std::filesystem::path, std::string>, LoadedModule const*> _found;
    };

    /// Whose a module is.
    enum class Owner : uint8_t
    {
        ModuleFolder, ///< The user has put it into a module folder, or it is next to such a one.
        Project,      ///< It came with the file.
    };

    /// @param place Where a module was found.
    /// @param importer Whose the file is that imports it.
    [[nodiscard]] Owner ownerOf(ModulePlace place, Owner importer) noexcept
    {
        switch (place)
        {
            case ModulePlace::SearchPath: return Owner::ModuleFolder;
            // A link in a module folder leads somewhere else, whose other files the user need not know.
            case ModulePlace::NextToRealFile: return Owner::Project;
            case ModulePlace::NextToImporter: break;
        }
        return importer;
    }

    /// @return Whether a path is a folder or lies below it.
    [[nodiscard]] bool isIn(std::filesystem::path const& folder, std::filesystem::path const& path)
    {
        return std::ranges::mismatch(folder, path).in1 == folder.end();
    }

    /// @param file A session file as it was given; it can be a link.
    /// @param moduleFolders The module folders.
    /// @return The folders whose modules come with the file, whatever way leads to them.
    [[nodiscard]] std::vector<std::filesystem::path> projectOf(
        std::filesystem::path const& file,
        std::vector<std::filesystem::path> const& moduleFolders,
        ModuleSource const& source)
    {
        auto folders =
            std::vector { source.canonical(file.parent_path()), source.canonical(file).parent_path() };
        // Something that was cloned into a module folder is one thing, also if the file is deep in it.
        for (auto const& each: moduleFolders)
        {
            auto const moduleFolder = source.canonical(each);
            for (auto& folder: folders)
                if (auto const [end, next] = std::ranges::mismatch(moduleFolder, folder);
                    end == moduleFolder.end() && next != folder.end())
                    folder = moduleFolder / *next;
        }
        return folders;
    }

    /// @param graph The modules that a file imports.
    /// @param lines Its import lines.
    /// @return For each module the first line that leads to it.
    [[nodiscard]] std::vector<SourceRange> linesOf(ImportGraph const& graph,
                                                   std::span<syntax::Identifier const> lines)
    {
        auto places = std::vector<std::optional<SourceRange>>(graph.modules.size());
        for (auto const& line: lines)
        {
            auto const module = graph.imports.find(line.name);
            if (module == graph.imports.end())
                continue;
            auto left = std::vector { module->second };
            while (!left.empty())
            {
                auto const index = left.back();
                left.pop_back();
                if (places[index])
                    continue;
                places[index] = line.range;
                left.append_range(graph.modules[index].imports | std::views::values);
            }
        }
        return places
               | std::views::transform([](auto const& place) { return place.value_or(SourceRange {}); })
               | std::ranges::to<std::vector>();
    }

    /// @return The import lines of a file.
    [[nodiscard]] std::vector<syntax::Identifier> importLinesOf(syntax::File const& file)
    {
        auto lines = std::vector<syntax::Identifier> {};
        for (auto const& statement: file.statements)
            if (auto const* const import = std::get_if<syntax::ImportStmt>(&statement->node))
                lines.push_back(import->module);
        return lines;
    }

    /// @param file The name of the file with the import line; empty for a typed line.
    /// @return What was found in a module, as a diagnostic about that line.
    [[nodiscard]] Diagnostic atLine(Diagnostic diagnostic, std::string const& file, SourceRange const& line)
    {
        diagnostic.message = std::format("{}:{}:{}: {}",
                                         diagnostic.file,
                                         diagnostic.range.line,
                                         diagnostic.range.column,
                                         diagnostic.message);
        diagnostic.file = file;
        diagnostic.range = line;
        diagnostic.fix.clear(); // It belongs to the text of the module.
        return diagnostic;
    }

    /// @param file The same.
    [[nodiscard]] Diagnostic noticeAt(std::string const& file,
                                      SourceRange const& line,
                                      std::string message,
                                      std::string hint = {})
    {
        return { .severity = Severity::Note,
                 .message = std::move(message),
                 .file = file,
                 .range = line,
                 .hint = std::move(hint) };
    }

    /// @param importer The canonical path of a file.
    /// @param imports What it imports, by the places in the graph.
    /// @return These modules.
    [[nodiscard]] std::vector<SessionModules::Need> needsOf(std::filesystem::path const& importer,
                                                            ModuleImports const& imports,
                                                            ImportGraph const& graph,
                                                            WatchedSource const& source)
    {
        auto needs =
            imports | std::views::transform([&](auto const& import) {
                auto const& module = graph.modules[import.second];
                auto const& found = source.foundFor(importer, import.first);
                return SessionModules::Need { .path = module.path,
                                              .name = module.name,
                                              .place = found.place,
                                              .writtenName = import.first,
                                              .found = found.location.empty() ? found.path : found.location };
            })
            | std::ranges::to<std::vector>();
        std::ranges::sort(needs);
        return needs;
    }
} // namespace

SessionModules::SessionModules(Catalogue const& catalogue,
                               core::platform::FileSystem const& files,
                               std::vector<std::filesystem::path> folders,
                               EffectChecks effects):
    _catalogue { &catalogue }, _files { &files }, _folders { std::move(folders) }, _effects { effects }
{
}

/// @return Whether the file of a module that could not be run has the same text as then, and so have all that
///         it needs.
bool SessionModules::isAsBefore(Module const& former, ReadImports const* read) const
{
    auto const textOf = [&](std::filesystem::path const& path) -> std::expected<std::string, std::string> {
        if (read == nullptr)
            return _files->readFile(path);
        for (auto const& module: read->modules | std::views::values)
            if (module && module->path == path)
                return module->source;
        return std::unexpected { std::string {} };
    };
    auto left = std::vector { &former };
    auto seen = std::set<std::filesystem::path> {};
    while (!left.empty())
    {
        auto const* const module = left.back();
        left.pop_back();
        if (!seen.insert(module->path).second)
            continue;
        if (textOf(module->path) != std::expected<std::string, std::string> { module->source })
            return false;
        for (auto const& need: module->needs)
        {
            auto const isNeeded = [&](ByPath const& modules) {
                auto const found = modules.find(need.path);
                return found != modules.end() && found->second.name == need.name;
            };
            if (isNeeded(_former))
                left.push_back(&_former.at(need.path));
            else if (!isNeeded(_kept))
                return false;
        }
    }
    return true;
}

/// Forgets the names of modules whose import lines lead to other files than before, since a new file can come
/// first now.
/// @param needs What each module of the graph imports.
/// @return Whether there are some, so that the graph has the wrong names.
bool SessionModules::dropOtherImports(ImportGraph const& graph, std::span<std::vector<Need> const> needs)
{
    auto const count = _former.size();
    for (auto const& [module, imports]: std::views::zip(graph.modules, needs))
        if (auto const former = _former.find(module.path);
            former != _former.end() && former->second.name == module.name && former->second.needs != imports)
            _former.erase(former);
    return _former.size() != count;
}

/// @return What the next modules have to respect.
EarlierModules SessionModules::earlier(ReadImports const* read) const
{
    auto modules = EarlierModules { .kept = {}, .named = {}, .taken = _names };
    for (auto const& [path, module]: _kept)
        modules.kept.emplace(path, module.name);
    for (auto const& [path, module]: _former)
        if (isAsBefore(module, read))
            modules.named.emplace(path, module.name);
    return modules;
}

/// Tells once for each file that it is different from what is kept, also for those that a kept module needs.
/// @param module A kept module, with the present text of its file.
/// @param file The name of the file that imports it.
/// @param line The line there.
void SessionModules::noteChanges(ImportedModule const& module,
                                 std::string const& file,
                                 SourceRange const& line,
                                 Loaded& loaded)
{
    auto left = std::vector { module.path };
    auto seen = std::set<std::filesystem::path> {};
    while (!left.empty())
    {
        auto const path = std::move(left.back());
        left.pop_back();
        if (!seen.insert(path).second)
            continue;
        auto const& kept = _kept.at(path);
        left.append_range(kept.needs | std::views::transform(&Need::path));
        auto const isSame =
            path == module.path
                ? module.source == kept.source
                : _files->readFile(path) == std::expected<std::string, std::string> { kept.source };
        if (!isSame && _shown.changes.insert(path).second)
            loaded.notices.push_back(
                noticeAt(file,
                         line,
                         std::format("'{}' is different now; this shell keeps the version that it has read",
                                     pathForMessage(path)),
                         "start a new shell to use the new one"));
    }
}

/// Fills Loaded::files and Loaded::imports.
/// @param needs What the file imports.
/// @param modules Those that were loaded for it. Of a kept one, the imports are not among them.
/// @param project See projectOf().
void SessionModules::addFiles(std::vector<Need> const& needs,
                              std::span<Module const> modules,
                              std::span<std::filesystem::path const> project,
                              Loaded& loaded) const
{
    auto const find = [&](std::filesystem::path const& path) -> Module const& {
        auto const module = std::ranges::find(modules, path, &Module::path);
        return module == modules.end() ? _kept.at(path) : *module;
    };
    auto files = std::map<std::filesystem::path, NeededFile> {};
    // One can be reached in both ways.
    auto seen = std::set<std::pair<std::filesystem::path, Owner>> {};
    auto left = std::vector<std::pair<Module const*, Owner>> {};
    /// @return Those of the imports that come with the project.
    auto const follow = [&](std::vector<Need> const& imports, Owner importer) {
        auto own = std::vector<NeededImport> {};
        for (auto const& need: imports)
        {
            auto const isInProject = std::ranges::any_of(project, [&](auto const& folder) {
                return isIn(folder, need.path) || isIn(folder, need.found);
            });
            auto const owner = isInProject ? Owner::Project : ownerOf(need.place, importer);
            if (owner == Owner::Project)
                own.push_back({ .name = need.writtenName, .found = need.found, .path = need.path });
            if (seen.emplace(need.path, owner).second)
                left.emplace_back(&find(need.path), owner);
        }
        std::ranges::sort(own);
        return own;
    };
    loaded.imports = follow(needs, Owner::Project);
    while (!left.empty())
    {
        auto const [module, owner] = left.back();
        left.pop_back();
        auto imports = follow(module->needs, owner);
        if (owner == Owner::Project)
            files.insert_or_assign(module->path,
                                   NeededFile { .path = module->path,
                                                .text = module->source,
                                                .location = {},
                                                .imports = std::move(imports) });
    }
    loaded.files = files | std::views::values | std::ranges::to<std::vector>();
}

std::filesystem::path SessionModules::canonical(std::filesystem::path const& path) const
{
    return FileModuleSource { *_files, {} }.canonical(path);
}

SessionModules::Loaded SessionModules::load(syntax::File const& file,
                                            std::filesystem::path const& place,
                                            ImportOrigin origin,
                                            ReadImports const* read)
{
    auto loaded = Loaded {};
    auto const lines = importLinesOf(file);
    if (lines.empty())
        return loaded;

    // One remembers what is in a folder, so each call needs a new one.
    auto forLine = TypedLineSource { *_files, _folders, origin == ImportOrigin::Typed ? place : "" };
    auto forFile = FileModuleSource { *_files, _folders };
    auto const isTyped = origin == ImportOrigin::Typed;
    auto source = WatchedSource { isTyped ? static_cast<ModuleSource&>(forLine) : forFile, read };
    auto const& path = isTyped ? forLine.line() : place;
    auto graph = ImportGraph {};
    auto needs = std::vector<std::vector<Need>> {}; // Like the modules of the graph.
    do
    {
        auto diagnostics = Diagnostics { file.name };
        graph = loadImports(file, path, source, diagnostics, earlier(read));
        loaded.diagnostics = listOf(diagnostics);
        needs = graph.modules | std::views::transform([&](ImportedModule const& module) {
                    return needsOf(module.path, module.imports, graph, source);
                })
                | std::ranges::to<std::vector>();
    } while (dropOtherImports(graph, needs));

    auto const places = linesOf(graph, lines);
    auto modules = std::vector<Module> {}; // Like those of the graph.
    auto isFaulty = std::vector<bool> {};
    auto const exportsOf = [&](ModuleImports const& imports) {
        auto exports = ModuleExports {};
        for (auto const& [name, index]: imports)
            if (readabilityOf(modules[index].source) == Readable::Yes)
                exports.emplace(name, modules[index].interface);
        return exports;
    };
    for (auto const& [index, module]: std::views::enumerate(graph.modules))
    {
        auto const& line = places[static_cast<std::size_t>(index)];
        if (auto const kept = _kept.find(module.path); kept != _kept.end())
        {
            noteChanges(module, file.name, line, loaded);
            modules.push_back(kept->second);
            isFaulty.push_back(false);
            continue;
        }
        auto const imported = exportsOf(module.imports);
        auto const needsFaulty = std::ranges::any_of(module.imports | std::views::values,
                                                     [&](std::size_t needed) { return isFaulty[needed]; });
        auto const isUnreadable =
            std::ranges::any_of(module.imports | std::views::values, [&](std::size_t needed) {
                return readabilityOf(modules[needed].source) == Readable::No;
            });
        auto const stateOfModules = isUnreadable  ? ImportedModules::Unreadable
                                    : needsFaulty ? ImportedModules::Faulty
                                                  : ImportedModules::Right;
        auto const [typed, ownership] = checkModuleFile(module,
                                                        *_catalogue,
                                                        imported,
                                                        { .checks = _effects,
                                                          .place = EffectPlace::File,
                                                          .modules = stateOfModules,
                                                          .extent = FileExtent::Whole });
        auto tree =
            module.diagnostics.hasErrors() || needsFaulty
                ? std::nullopt
                : lower(typed, ownership, *_catalogue, imported, module.diagnostics, nullptr, module.name);
        auto result = Module {
            .name = module.name,
            .path = module.path,
            .source = module.source,
            .interface = sharedInterfaceOf(typed, ownership, module, imported),
            .needs = needs[static_cast<std::size_t>(index)],
            .canChangeNames =
                (tree && std::ranges::any_of(tree->usedCommands(), syntax::changesNames))
                || std::ranges::any_of(module.imports | std::views::values,
                                       [&](std::size_t needed) { return modules[needed].canChangeNames; }),
        };
        for (auto const& diagnostic: module.diagnostics.all())
            loaded.diagnostics.push_back(atLine(diagnostic, file.name, line));
        isFaulty.push_back(!tree || module.diagnostics.hasErrors());
        if (!isFaulty.back())
            loaded.newModules.push_back({ .module = result, .tree = *std::move(tree) });
        modules.push_back(std::move(result));
    }

    loaded.imported = exportsOf(graph.imports);
    addFiles(needsOf(source.canonical(path), graph.imports, graph, source),
             modules,
             isTyped ? std::vector<std::filesystem::path> {} : projectOf(place, _folders, source),
             loaded);
    loaded.read = source.takeRead();
    for (auto const& line: lines)
    {
        auto const found = graph.imports.find(line.name);
        if (found == graph.imports.end())
            continue;
        auto const& module = modules[found->second];
        if (module.canChangeNames)
            loaded.nameChangers.insert(module.name);
        if (isTyped && forLine.isFromWorkingDirectory(module.path)
            && _shown.places.insert(module.path).second)
            loaded.notices.push_back(
                noticeAt(file.name,
                         line.range,
                         std::format("the module '{}' is '{}'", line.name, pathForMessage(module.path))));
    }
    if (haveErrors(loaded.diagnostics))
        loaded.newModules.clear();
    return loaded;
}

std::vector<typedtree::Tree> SessionModules::giveOut(Loaded loaded)
{
    auto trees = std::vector<typedtree::Tree> {};
    for (auto& [module, tree]: loaded.newModules)
    {
        auto const path = module.path;
        _former.erase(path);
        _names.insert(module.name);
        _kept.insert_or_assign(path, std::move(module));
        trees.push_back(std::move(tree));
    }
    return trees;
}

SessionModules::Module const* SessionModules::find(std::string_view name) const
{
    for (auto const* const modules: { &_kept, &_former })
        for (auto const& module: *modules | std::views::values)
            if (module.name == name || pathForMessage(module.path) == name)
                return &module;
    return nullptr;
}

void SessionModules::forget(std::span<std::string const> modules)
{
    for (auto const& name: modules)
    {
        auto const kept = std::ranges::find(
            _kept, name, [](auto const& each) -> std::string const& { return each.second.name; });
        if (kept == _kept.end())
            continue;
        _former.insert_or_assign(kept->first, std::move(kept->second));
        _kept.erase(kept);
    }
}

} // namespace endo::frontend
