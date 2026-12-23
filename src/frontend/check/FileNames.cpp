// SPDX-License-Identifier: Apache-2.0
#include <format>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <variant>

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
        void addAll(std::span<syntax::StmtPtr const> statements, NameTable& names) const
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
            defined.clear(); // a module can have the name of a type
            for (auto const& statement: statements)
                if (auto const* const module = std::get_if<syntax::ModuleDecl>(&statement->node))
                {
                    std::ignore = isNew("module", module->name);
                    addAll(statementsOf(*module), names.module(module->name.name));
                }
        }

      private:
        static void add(syntax::TypeDecl const& type, NameTable& names)
        {
            auto const& name = type.name.name;
            auto const path = names.path().empty() ? name : std::format("{}.{}", names.path(), name);
            names.addType(name, { .module = {}, .name = path }, casesOf(&type), formOf(&type), &type);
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
    };

    /// @param prefix What stands in front of each name, as in `Inner.`
    void addTypes(std::span<syntax::StmtPtr const> statements,
                  std::string const& prefix,
                  ModuleInterface& interface)
    {
        for (auto const& statement: statements)
            if (auto const* const type = std::get_if<syntax::TypeDecl>(&statement->node))
                interface.types.emplace(prefix + type->name.name, casesOf(type));
            else if (auto const* const module = std::get_if<syntax::ModuleDecl>(&statement->node))
                addTypes(statementsOf(*module), std::format("{}{}.", prefix, module->name.name), interface);
            else if (auto const* const lost = std::get_if<syntax::ErrorStmt>(&statement->node))
                for (auto const& name: lost->names)
                    interface.lostNames.push_back(prefix + name);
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
