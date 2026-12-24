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
            if (loaded && !_moduleFolders.contains(folderOf(*loaded)))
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

    /// Notes which modules another source finds in the module folders.
    class WatchedSource final: public ModuleSource
    {
      public:
        /// @param source Finds the modules; must outlive this object.
        /// @param folders The module folders.
        /// @param texts See SessionModules::load().
        WatchedSource(ModuleSource& source,
                      std::vector<std::filesystem::path> const& folders,
                      std::optional<std::span<NeededFile const>> texts):
            _source { source }, _texts { texts }
        {
            for (auto const& folder: folders)
                _folders.push_back(source.canonical(folder));
        }

        /// @return Whether a module was only found in module folders.
        [[nodiscard]] bool isFromModuleFolder(std::filesystem::path const& module) const
        {
            return !_others.contains(module);
        }

        [[nodiscard]] std::expected<LoadedModule, ImportError> load(
            std::string_view moduleName, std::filesystem::path const& importer) override
        {
            auto loaded = _source.load(moduleName, importer);
            auto const isBelow = [&](std::filesystem::path const& folder) {
                return std::ranges::mismatch(folder, loaded->location).in1 == folder.end();
            };
            if (!loaded || std::ranges::any_of(_folders, isBelow))
                return loaded;
            _others.insert(loaded->path);
            if (!_texts)
                return loaded;
            auto const text = std::ranges::find(*_texts, loaded->path, &NeededFile::path);
            if (text == _texts->end())
                return std::unexpected { ImportError { .message =
                                                           std::format("there is no module '{}'", moduleName),
                                                       .searched = {},
                                                       .hint = {} } };
            loaded->source = text->text;
            return loaded;
        }

        [[nodiscard]] std::filesystem::path canonical(std::filesystem::path const& path) const override
        {
            return _source.canonical(path);
        }

        void forgetFiles() override { _source.forgetFiles(); }

      private:
        ModuleSource& _source;
        std::vector<std::filesystem::path> _folders; ///< The canonical paths.
        std::optional<std::span<NeededFile const>> _texts;
        std::set<std::filesystem::path> _others; ///< The modules that were found somewhere else.
    };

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

    /// @return What was found in a module, as a diagnostic about an import line.
    [[nodiscard]] Diagnostic atLine(Diagnostic diagnostic, SourceRange const& line)
    {
        diagnostic.message = std::format("{}:{}:{}: {}",
                                         diagnostic.file,
                                         diagnostic.range.line,
                                         diagnostic.range.column,
                                         diagnostic.message);
        diagnostic.file.clear();
        diagnostic.range = line;
        return diagnostic;
    }

    [[nodiscard]] Diagnostic noticeAt(SourceRange const& line, std::string message, std::string hint = {})
    {
        return { .severity = Severity::Note,
                 .message = std::move(message),
                 .file = {},
                 .range = line,
                 .hint = std::move(hint) };
    }

    /// @return Which modules a file imports, by their places in the graph.
    [[nodiscard]] std::vector<SessionModules::Need> needsOf(ModuleImports const& imports,
                                                            ImportGraph const& graph)
    {
        auto needs = imports | std::views::values | std::views::transform([&](std::size_t index) {
                         auto const& module = graph.modules[index];
                         return SessionModules::Need { .path = module.path, .name = module.name };
                     })
                     | std::ranges::to<std::vector>();
        std::ranges::sort(needs);
        return needs;
    }
} // namespace

SessionModules::SessionModules(Catalogue const& catalogue,
                               core::platform::FileSystem const& files,
                               std::vector<std::filesystem::path> folders):
    _catalogue { &catalogue }, _files { &files }, _folders { std::move(folders) }
{
}

/// @return Whether the file of a module that could not be run has the same text as then, and so have all that
///         it needs.
bool SessionModules::isAsBefore(Module const& former) const
{
    auto left = std::vector { &former };
    auto seen = std::set<std::filesystem::path> {};
    while (!left.empty())
    {
        auto const* const module = left.back();
        left.pop_back();
        if (!seen.insert(module->path).second)
            continue;
        if (_files->readFile(module->path) != std::expected<std::string, std::string> { module->source })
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
/// @return Whether there are some, so that the graph has the wrong names.
bool SessionModules::dropOtherImports(ImportGraph const& graph)
{
    auto const count = _former.size();
    for (auto const& module: graph.modules)
        if (auto const former = _former.find(module.path);
            former != _former.end() && former->second.name == module.name
            && former->second.needs != needsOf(module.imports, graph))
            _former.erase(former);
    return _former.size() != count;
}

/// @return What the next modules have to respect.
EarlierModules SessionModules::earlier() const
{
    auto modules = EarlierModules { .kept = {}, .named = {}, .taken = _names };
    for (auto const& [path, module]: _kept)
        modules.kept.emplace(path, module.name);
    for (auto const& [path, module]: _former)
        if (isAsBefore(module))
            modules.named.emplace(path, module.name);
    return modules;
}

/// Tells once for each file that it is different from what is kept, also for those that a kept module needs.
/// @param module A kept module, with the present text of its file.
/// @param line The line that imports it.
void SessionModules::noteChanges(ImportedModule const& module, SourceRange const& line, Loaded& loaded)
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
                noticeAt(line,
                         std::format("'{}' is different now; this shell keeps the version that it has read",
                                     pathForMessage(path)),
                         "start a new shell to use the new one"));
    }
}

/// Adds the text of a module that was not found in a module folder. If it is kept, those that it needs were
/// not looked for again.
void SessionModules::addFilesOf(Module const& module,
                                std::map<std::filesystem::path, std::string>& texts) const
{
    auto left = std::vector { &module };
    auto seen = std::set<std::filesystem::path> {};
    while (!left.empty())
    {
        auto const* const each = left.back();
        left.pop_back();
        if (!seen.insert(each->path).second)
            continue;
        if (!each->isFromModuleFolder)
            texts.insert_or_assign(each->path, each->source);
        for (auto const& need: each->needs)
            if (auto const kept = _kept.find(need.path); kept != _kept.end())
                left.push_back(&kept->second);
    }
}

std::filesystem::path SessionModules::canonical(std::filesystem::path const& path) const
{
    return FileModuleSource { *_files, {} }.canonical(path);
}

SessionModules::Loaded SessionModules::load(syntax::File const& file,
                                            std::filesystem::path const& place,
                                            ImportOrigin origin,
                                            std::optional<std::span<NeededFile const>> texts)
{
    auto loaded = Loaded {};
    auto const lines = importLinesOf(file);
    if (lines.empty())
        return loaded;

    // One remembers what is in a folder, so each call needs a new one.
    auto forLine = TypedLineSource { *_files, _folders, origin == ImportOrigin::Typed ? place : "" };
    auto forFile = FileModuleSource { *_files, _folders };
    auto const isTyped = origin == ImportOrigin::Typed;
    auto source = WatchedSource { isTyped ? static_cast<ModuleSource&>(forLine) : forFile, _folders, texts };
    auto const& path = isTyped ? forLine.line() : place;
    auto graph = ImportGraph {};
    do
    {
        auto diagnostics = Diagnostics { file.name };
        graph = loadImports(file, path, source, diagnostics, earlier());
        loaded.diagnostics = listOf(diagnostics);
    } while (dropOtherImports(graph));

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
            noteChanges(module, line, loaded);
            modules.push_back(kept->second);
            modules.back().isFromModuleFolder = source.isFromModuleFolder(module.path);
            isFaulty.push_back(false);
            continue;
        }
        auto const imported = exportsOf(module.imports);
        auto const typed = checkModuleFile(module, *_catalogue, imported);
        auto const needsFaulty = std::ranges::any_of(module.imports | std::views::values,
                                                     [&](std::size_t needed) { return isFaulty[needed]; });
        auto tree = module.diagnostics.hasErrors() || needsFaulty
                        ? std::nullopt
                        : lower(typed, *_catalogue, imported, module.diagnostics, nullptr, module.name);
        auto result = Module {
            .name = module.name,
            .path = module.path,
            .source = module.source,
            .interface = sharedInterfaceOf(typed, module, imported),
            .needs = needsOf(module.imports, graph),
            .isFromModuleFolder = source.isFromModuleFolder(module.path),
            .canChangeNames =
                (tree && std::ranges::any_of(tree->usedCommands(), syntax::changesNames))
                || std::ranges::any_of(module.imports | std::views::values,
                                       [&](std::size_t needed) { return modules[needed].canChangeNames; }),
        };
        for (auto const& diagnostic: module.diagnostics.all())
            loaded.diagnostics.push_back(atLine(diagnostic, line));
        isFaulty.push_back(!tree || module.diagnostics.hasErrors());
        if (!isFaulty.back())
            loaded.newModules.push_back({ .module = result, .tree = *std::move(tree) });
        modules.push_back(std::move(result));
    }

    loaded.imported = exportsOf(graph.imports);
    auto files = std::map<std::filesystem::path, std::string> {};
    for (auto const& module: modules)
        addFilesOf(module, files);
    for (auto& [each, text]: files)
        loaded.files.push_back({ .path = each, .text = std::move(text) });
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
            loaded.notices.push_back(noticeAt(
                line.range, std::format("the module '{}' is '{}'", line.name, pathForMessage(module.path))));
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
