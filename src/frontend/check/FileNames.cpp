// SPDX-License-Identifier: Apache-2.0
#include <format>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <variant>

#include <frontend/check/FileKind.hpp>
#include <frontend/check/FileNames.hpp>

namespace endo::frontend
{

namespace
{
    /// Adds the names of a file, or of an inline module, to a table.
    class FileNameCollector
    {
      public:
        FileNameCollector(ModuleExports const& imported, Diagnostics& diagnostics):
            _imported { imported }, _diagnostics { diagnostics }
        {
        }

        /// @param names The names of the module around the statements.
        void addAll(std::span<syntax::StmtPtr const> statements, NameTable& names)
        {
            auto defined = std::set<std::string_view> {};
            auto const isNew = [&](std::string_view what, syntax::Identifier const& name) {
                if (defined.insert(name.name).second)
                    return true;
                _diagnostics.error(name.range,
                                   std::format("the {} '{}' is defined twice", what, name.name),
                                   "write another name");
                return false;
            };
            for (auto const& statement: statements)
            {
                forEachDefinedName(*statement, [&](std::string_view name) { names.later().add(name); });
                if (auto const* const type = std::get_if<syntax::TypeDecl>(&statement->node))
                {
                    if (isNew("type", type->name))
                        add(*type, names);
                }
                else if (auto const* const lost = std::get_if<syntax::ErrorStmt>(&statement->node))
                {
                    for (auto const& name: lost->names)
                        names.add(name, { .kind = NameKind::Lost, .inside = nullptr });
                }
                else if (auto const* const import = std::get_if<syntax::ImportStmt>(&statement->node))
                {
                    add(*import, names);
                }
            }
            if (names.path().empty())
                _files = importedFiles(statements);
            defined.clear(); // a module can have the name of a type
            for (auto const& statement: statements)
                if (auto const* const module = std::get_if<syntax::ModuleDecl>(&statement->node))
                {
                    if (isNew("module", module->name))
                        checkFile(module->name, names);
                    addAll(statementsOf(*module), names.module(module->name.name));
                }
        }

      private:
        /// @return The names of the imported files, each by the name in `import`.
        [[nodiscard]] std::map<std::string, std::string, std::less<>> importedFiles(
            std::span<syntax::StmtPtr const> statements) const
        {
            auto files = std::map<std::string, std::string, std::less<>> {};
            for (auto const& statement: statements)
                if (auto const* const import = std::get_if<syntax::ImportStmt>(&statement->node))
                {
                    auto const& name = import->module.name;
                    auto const found = _imported.find(name);
                    files.emplace(name, fileOfModule(found == _imported.end() ? name : found->second->name));
                }
            return files;
        }

        /// Reports a module that has the name of an imported file, since nobody could tell which one is
        /// meant.
        /// @param names The names of the module around it.
        void checkFile(syntax::Identifier const& name, NameTable& names)
        {
            auto const path =
                names.path().empty() ? name.name : std::format("{}.{}", names.path(), name.name);
            auto const file = _files.find(path);
            if (file == _files.end())
                return;
            _diagnostics.error(
                name.range,
                std::format("the module '{}' has the name of the imported file {}", path, file->second),
                "write another name");
            names.replaceModule(name.name);
            // The modules in it are in the way of files only because of its name.
            std::erase_if(_files, [&](auto const& each) { return each.first.starts_with(path + "."); });
        }

        static void add(syntax::TypeDecl const& type, NameTable& names)
        {
            auto const& name = type.name.name;
            auto const path = names.path().empty() ? name : std::format("{}.{}", names.path(), name);
            names.addType(name, { .module = {}, .name = path }, describe(type));
        }

        void add(syntax::ImportStmt const& import, NameTable& names) const
        {
            if (!names.path().empty())
                return; // An error in an inline module.
            auto const& name = import.module.name;
            auto const found = _imported.find(name);
            auto const isLoaded = found != _imported.end();
            auto const module = isLoaded ? namesOf(*found->second, name) : std::make_shared<NameTable>(name);
            if (!isLoaded)
                module->setUnknown();
            auto const place = placeOf(names, name, ModuleReason::Path);
            place.table.addModule(place.name, module);
        }

        ModuleExports const& _imported;
        Diagnostics& _diagnostics;
        std::map<std::string, std::string, std::less<>> _files; ///< See importedFiles().
    };

    /// @param prefix What stands in front of each name, as in `Inner.`
    void addTypes(std::span<syntax::StmtPtr const> statements,
                  std::string const& prefix,
                  ModuleInterface& interface)
    {
        for (auto const& statement: statements)
            if (auto const* const type = std::get_if<syntax::TypeDecl>(&statement->node))
            {
                auto described = describe(*type);
                described.isCollected = type->collected.has_value();
                described.isOwned = type->owned.has_value();
                if (auto const* const record = std::get_if<syntax::RecordDecl>(&type->definition))
                    for (auto const& field: record->fields)
                        if (field.changing)
                            described.changingFields.insert(field.name);
                interface.types.emplace(prefix + type->name.name, std::move(described));
            }
            else if (auto const* const module = std::get_if<syntax::ModuleDecl>(&statement->node))
            {
                addTypes(statementsOf(*module), std::format("{}{}.", prefix, module->name.name), interface);
            }
            else if (auto const* const lost = std::get_if<syntax::ErrorStmt>(&statement->node))
            {
                for (auto const& name: lost->names)
                    interface.lostNames.push_back(prefix + name);
            }
    }
} // namespace

std::span<syntax::StmtPtr const> statementsOf(syntax::ModuleDecl const& module)
{
    auto const* const block = std::get_if<syntax::Block>(&module.body->node);
    return block == nullptr ? std::span<syntax::StmtPtr const> {} : block->statements;
}

void addFileNames(std::span<syntax::StmtPtr const> statements,
                  ModuleExports const& imported,
                  NameTable& names,
                  Diagnostics& diagnostics)
{
    FileNameCollector { imported, diagnostics }.addAll(statements, names);
}

void addTypesTo(std::span<syntax::StmtPtr const> statements, ModuleInterface& interface)
{
    addTypes(statements, {}, interface);
}

} // namespace endo::frontend
