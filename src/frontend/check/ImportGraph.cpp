// SPDX-License-Identifier: Apache-2.0
#include <core/Utf8Path.hpp>

#include <algorithm>
#include <cstdint>
#include <format>
#include <iterator>
#include <optional>
#include <ranges>
#include <string_view>
#include <utility>
#include <variant>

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
        ImportWalk(ModuleSource& source, Diagnostics& diagnostics):
            _source { source }, _diagnostics { diagnostics }
        {
        }

        /// Loads what a file imports. Can be called once.
        [[nodiscard]] ImportGraph run(syntax::File const& file, std::filesystem::path const& path)
        {
            enter({ .name = core::pathToUtf8(path.stem()), .path = _source.canonical(path) },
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
            return std::move(_graph);
        }

      private:
        /// Which file it is.
        struct Identity
        {
            std::string name;           ///< Its name in the whole program.
            std::filesystem::path path; ///< Its path.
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
            _names.emplace(identity.name, identity.path);
            _entered.emplace(identity.path, std::nullopt);
            _visits.push_back({ .identity = std::move(identity),
                                .module = std::move(module),
                                .lines = std::move(lines),
                                .next = 0,
                                .imports = {} });
        }

        /// Follows one import of the current file.
        void follow(syntax::Identifier const& line)
        {
            auto loaded = _source.load(line.name, _visits.back().identity.path);
            if (!loaded)
            {
                report(line.range, loaded.error());
                return;
            }
            if (auto const known = _entered.find(loaded->path); known != _entered.end())
            {
                if (known->second)
                    _visits.back().imports.insert_or_assign(line.name, *known->second);
                else
                    reportCircle(line.range, loaded->path);
                return;
            }

            auto name = loaded->place == ModulePlace::NextToImporter
                            ? std::format("{}{}", folderOf(_visits.back().identity.name), line.name)
                            : line.name;
            if (auto const other = _names.find(name); other != _names.end())
            {
                current().error(line.range,
                                std::format("this program has two modules '{}'", name),
                                std::format("rename '{}' or '{}'",
                                            pathForMessage(other->second),
                                            pathForMessage(loaded->path)));
                return;
            }
            auto diagnostics = Diagnostics { pathForMessage(loaded->path) };
            auto file = syntax::parse(loaded->source, pathForMessage(loaded->path), diagnostics);
            auto lines = importsOf(file);
            enter({ .name = std::move(name), .path = std::move(loaded->path) },
                  std::move(lines),
                  Parsed { .writtenName = line.name,
                           .source = std::move(loaded->source),
                           .file = std::move(file),
                           .diagnostics = std::move(diagnostics) });
        }

        /// Puts the current module behind those that it needs, and goes back to the file that imports it.
        void leave()
        {
            auto visit = std::move(_visits.back());
            _visits.pop_back();
            auto const index = _graph.modules.size();
            _entered.insert_or_assign(visit.identity.path, index);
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

        /// Reports an import of a file that is being followed, with all files in between.
        void reportCircle(SourceRange range, std::filesystem::path const& path)
        {
            auto const first = std::ranges::find(
                _visits, path, [](Visit const& visit) -> auto const& { return visit.identity.path; });
            if (std::next(first) == _visits.end())
            {
                current().error(range,
                                std::format("the module '{}' imports itself", first->identity.name),
                                "remove this line");
                return;
            }
            auto chain = std::string {};
            for (auto const& visit: std::ranges::subrange(first, _visits.end()))
                chain += std::format("{} -> ", visit.identity.name);
            current().error(range,
                            std::format("circular import: {}{}", chain, first->identity.name),
                            "put what they need from each other into a module that imports neither");
        }

        ModuleSource& _source;
        Diagnostics& _diagnostics;
        ImportGraph _graph;
        std::vector<Visit> _visits; ///< The files from the program to the current one.
        /// Every file so far, with its place in the graph once all that it imports is there.
        std::map<std::filesystem::path, std::optional<std::size_t>> _entered;
        std::map<std::string, std::filesystem::path, std::less<>> _names; ///< Every file so far, by name.
    };
} // namespace

ImportGraph loadImports(syntax::File const& file,
                        std::filesystem::path const& path,
                        ModuleSource& source,
                        Diagnostics& diagnostics)
{
    return ImportWalk { source, diagnostics }.run(file, path);
}

} // namespace endo::frontend
