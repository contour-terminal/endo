// SPDX-License-Identifier: Apache-2.0
#include <core/Utf8Path.hpp>

#include <cstdint>
#include <format>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>
#include <variant>

#include <frontend/check/FileKind.hpp>
#include <frontend/check/ImportGraph.hpp>
#include <frontend/syntax/Parser.hpp>

namespace endo::frontend
{

namespace
{
    /// Appends the imports among statements and in the inline modules there.
    void collectImports(std::vector<syntax::StmtPtr> const& statements,
                        std::vector<syntax::Identifier>& imports)
    {
        for (auto const& statement: statements)
        {
            if (auto const* const import = std::get_if<syntax::ImportStmt>(&statement->node))
                imports.push_back(import->module);
            else if (auto const* const module = std::get_if<syntax::ModuleDecl>(&statement->node))
                if (auto const* const block = std::get_if<syntax::Block>(&module->body->node))
                    collectImports(block->statements, imports);
        }
    }

    /// @return The imports of a file that count, in source order.
    [[nodiscard]] std::vector<syntax::Identifier> importsOf(syntax::File const& file)
    {
        auto imports = std::vector<syntax::Identifier> {};
        collectImports(file.statements, imports);
        return imports;
    }

    /// @param name The name of a module in the whole program.
    /// @return What the names of the modules in its folder start with, as `Tools.` for `Tools.A`.
    [[nodiscard]] std::string_view folderOf(std::string_view name)
    {
        auto const dot = name.rfind('.');
        return dot == std::string_view::npos ? std::string_view {} : name.substr(0, dot + 1);
    }

    /// Walks the imports of a program, depth first. The files on the way from the program to the current one
    /// are on a stack of its own, since there can be more of them than calls that fit on that of the thread.
    class ImportWalk
    {
      public:
        /// @param source Finds the modules; must outlive this object.
        /// @param diagnostics Receives the errors for the import lines of the program; must outlive this
        ///                    object.
        /// @param earlier The modules that the program has already; must outlive this object.
        ImportWalk(ModuleSource& source, Diagnostics& diagnostics, EarlierModules const& earlier):
            _source { source }, _diagnostics { diagnostics }, _earlier { earlier }
        {
            // A program that goes on can have two modules of one name, so theirs is as good as a link's.
            for (auto const& name: earlier.taken)
                _names.emplace(name, Named { .path = {}, .reach = Reach::ThroughLink });
        }

        /// Loads what a file imports. Can be called once.
        [[nodiscard]] ImportGraph run(syntax::File const& file, std::filesystem::path const& path)
        {
            auto const stem = core::pathToUtf8(path.stem());
            enter({ .name = stem, .folder = {}, .path = _source.canonical(path), .location = path },
                  importsOf(file),
                  {});
            while (true)
            {
                auto& visit = _visits.back();
                if (visit.next < visit.lines.size())
                    follow(visit.lines[visit.next++]);
                else if (_visits.size() > 1)
                    leave();
                else
                    break;
            }
            _graph.imports = std::move(_visits.back().imports);
            if (fileKindOf(path) == typedtree::FileKind::Module)
                _graph.name = freeName(stem);
            return std::move(_graph);
        }

      private:
        /// How the program reaches a module.
        enum class Reach : uint8_t
        {
            ByName,      ///< By its name in the folder of the program or in a search path.
            ThroughLink, ///< It is next to a real file that is known by a link, so it may have another name.
        };

        /// Which file it is.
        struct Identity
        {
            std::string name;   ///< Its name in the whole program; for the program itself, that for messages.
            std::string folder; ///< What the names of the modules in its folder start with, as `Tools.`.
            std::filesystem::path path;     ///< Its canonical path.
            std::filesystem::path location; ///< The path by which it was found.
            Reach reach {};                 ///< How the program reaches it.
        };

        /// A module that has a name.
        struct Named
        {
            std::filesystem::path path; ///< Its canonical path.
            Reach reach {};             ///< How the program reaches it.
        };

        /// How far a file is.
        enum class Stage : uint8_t
        {
            Following, ///< Its imports are being followed.
            Finished,  ///< It is in the graph.
        };

        /// Where a file is.
        struct Progress
        {
            Stage stage {};       ///< How far it is.
            std::size_t index {}; ///< Its index in `_visits` or in the modules of the graph.
        };

        /// What belongs to a module but not to the program itself.
        struct Parsed
        {
            std::string writtenName; ///< The name in the import line that led to it.
            std::string source;      ///< Its text.
            syntax::File file;       ///< What the parser made of it.
            Diagnostics diagnostics; ///< Its errors.
        };

        /// A file whose imports are being followed.
        struct Visit
        {
            Identity identity;                     ///< The file.
            std::optional<Parsed> module;          ///< Nothing for the program itself.
            std::vector<syntax::Identifier> lines; ///< Its imports.
            std::size_t next {};                   ///< The first of them that has not been followed.
            ModuleImports imports;                 ///< Those that succeeded.
        };

        void enter(Identity identity, std::vector<syntax::Identifier> lines, std::optional<Parsed> module)
        {
            _entered.emplace(identity.path, Progress { .stage = Stage::Following, .index = _visits.size() });
            _visits.push_back({ .identity = std::move(identity),
                                .module = std::move(module),
                                .lines = std::move(lines),
                                .next = 0,
                                .imports = {} });
        }

        /// @return The name, or if another module has it, one like it that no import can have.
        [[nodiscard]] std::string freeName(std::string name) const
        {
            while (_names.contains(name))
                name.insert(0, "./");
            return name;
        }

        /// @param place Where a module was found.
        /// @param importer The file that imports it.
        /// @return How the program reaches the module.
        [[nodiscard]] static Reach reachOf(ModulePlace place, Identity const& importer) noexcept
        {
            switch (place)
            {
                case ModulePlace::NextToImporter: return importer.reach;
                case ModulePlace::NextToRealFile: return Reach::ThroughLink;
                case ModulePlace::SearchPath: break;
            }
            return Reach::ByName;
        }

        /// Follows one import of the current file.
        void follow(syntax::Identifier const& line)
        {
            auto const& importer = _visits.back().identity;
            auto loaded = _source.load(line.name, importer.location);
            if (!loaded)
            {
                report(line.range, loaded.error());
                return;
            }
            if (!loaded->interfaceFile.empty())
                current().warning(
                    line.range,
                    std::format("'{}' is not read, and not compared with the module", loaded->interfaceFile),
                    "delete it");
            if (auto const known = _entered.find(loaded->path); known != _entered.end())
            {
                if (known->second.stage == Stage::Finished)
                    _visits.back().imports.insert_or_assign(line.name, known->second.index);
                else
                    reportCircle(line.range, known->second.index);
                return;
            }

            if (auto const kept = _earlier.kept.find(loaded->path); kept != _earlier.kept.end())
            {
                addKept(line.name, kept->second, *std::move(loaded));
                return;
            }

            auto const isInFolder = loaded->place != ModulePlace::SearchPath;
            auto const reach = reachOf(loaded->place, importer);
            auto name = isInFolder ? importer.folder + line.name : line.name;
            auto folder = std::string { folderOf(name) };
            if (auto const known = _earlier.named.find(loaded->path); known != _earlier.named.end())
            {
                name = known->second;
            }
            else if (auto const other = _names.find(name); other != _names.end())
            {
                if (reach == Reach::ByName && other->second.reach == Reach::ByName)
                {
                    current().error(line.range,
                                    std::format("this program has two modules '{}'", name),
                                    std::format("rename '{}' or '{}'",
                                                pathForMessage(other->second.path),
                                                pathForMessage(loaded->path)));
                    return;
                }
                name = freeName(std::move(name));
            }
            _names.emplace(name, Named { .path = loaded->path, .reach = reach });
            auto diagnostics = Diagnostics { pathForMessage(loaded->path) };
            auto file = syntax::parse(loaded->source, pathForMessage(loaded->path), diagnostics);
            auto lines = importsOf(file);
            auto location = loaded->location.empty() ? loaded->path : std::move(loaded->location);
            enter({ .name = std::move(name),
                    .folder = std::move(folder),
                    .path = std::move(loaded->path),
                    .location = std::move(location),
                    .reach = reach },
                  std::move(lines),
                  Parsed { .writtenName = line.name,
                           .source = std::move(loaded->source),
                           .file = std::move(file),
                           .diagnostics = std::move(diagnostics) });
        }

        /// Adds a module that the program has already. Its imports are not followed.
        /// @param writtenName The name in the import line.
        /// @param name Its name in the program.
        void addKept(std::string const& writtenName, std::string const& name, LoadedModule loaded)
        {
            auto const index = _graph.modules.size();
            auto const file = pathForMessage(loaded.path);
            _entered.emplace(loaded.path, Progress { .stage = Stage::Finished, .index = index });
            _visits.back().imports.insert_or_assign(writtenName, index);
            _graph.modules.push_back({ .name = name,
                                       .path = std::move(loaded.path),
                                       .source = std::move(loaded.source),
                                       .file = { .name = file, .statements = {}, .uses = {}, .nodeCount = 0 },
                                       .diagnostics = Diagnostics { file },
                                       .imports = {} });
        }

        /// Puts the current module behind those that it needs, and goes back to the file that imports it.
        void leave()
        {
            auto visit = std::move(_visits.back());
            _visits.pop_back();
            auto const index = _graph.modules.size();
            _entered.insert_or_assign(visit.identity.path,
                                      Progress { .stage = Stage::Finished, .index = index });
            _visits.back().imports.insert_or_assign(std::move(visit.module->writtenName), index);
            _graph.modules.push_back({ .name = std::move(visit.identity.name),
                                       .path = std::move(visit.identity.path),
                                       .source = std::move(visit.module->source),
                                       .file = std::move(visit.module->file),
                                       .diagnostics = std::move(visit.module->diagnostics),
                                       .imports = std::move(visit.imports) });
        }

        /// @return Where the errors of the current file go.
        [[nodiscard]] Diagnostics& current()
        {
            auto& visit = _visits.back();
            return visit.module ? visit.module->diagnostics : _diagnostics;
        }

        void report(SourceRange range, ImportError const& error)
        {
            current().error(range, error.message, error.hint);
            if (error.searched.empty())
                return;
            auto places = std::string {};
            for (auto const& path: error.searched)
                places += std::format("{}{}", places.empty() ? "" : ", ", pathForMessage(path));
            current().note(range, std::format("searched for: {}", places));
        }

        /// Reports an import of a file that is being followed, with the files in between.
        /// @param first The index of that file in `_visits`.
        void reportCircle(SourceRange range, std::size_t first)
        {
            auto const circle = std::span { _visits }.subspan(first);
            auto const& name = circle.front().identity.name;
            if (circle.size() == 1)
            {
                current().error(
                    range, std::format("the module '{}' imports itself", name), "remove this line");
                return;
            }
            // There can be a circle for each module, so a message must not grow with their number.
            constexpr auto MaxShown = std::size_t { 10 };
            auto chain = std::string {};
            for (auto const& visit: circle | std::views::take(MaxShown))
                chain += std::format("{} -> ", visit.identity.name);
            if (circle.size() > MaxShown + 1)
                chain += "\u2026 -> ";
            if (circle.size() > MaxShown)
                chain += std::format("{} -> ", circle.back().identity.name);
            current().error(range,
                            std::format("circular import: {}{}", chain, name),
                            "put what they need from each other into a module that imports neither");
        }

        ModuleSource& _source;
        Diagnostics& _diagnostics;
        EarlierModules const& _earlier;
        ImportGraph _graph;
        std::vector<Visit> _visits; ///< The files from the program to the current one.
        std::map<std::filesystem::path, Progress> _entered; ///< Every file so far, by its canonical path.
        std::map<std::string, Named, std::less<>> _names;   ///< Every module so far, without the program.
    };
} // namespace

ImportGraph loadImports(syntax::File const& file,
                        std::filesystem::path const& path,
                        ModuleSource& source,
                        Diagnostics& diagnostics,
                        EarlierModules const& earlier)
{
    return ImportWalk { source, diagnostics, earlier }.run(file, path);
}

} // namespace endo::frontend
