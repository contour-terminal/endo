// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <span>
#include <string_view>
#include <variant>

#include <frontend/check/FileNames.hpp>
#include <ide/Definition.hpp>
#include <ide/SymbolType.hpp>
#include <ide/TreeWalk.hpp>

namespace endo::ide
{

using namespace frontend;

namespace
{
    /// @param name The name of a type, with the inline modules around it.
    /// @return Where it is defined among some statements; nothing if it is not there.
    [[nodiscard]] std::optional<SourceRange> placeOfType(std::span<syntax::StmtPtr const> statements,
                                                         std::string_view name)
    {
        auto const dot = name.find('.');
        for (auto const& statement: statements)
        {
            if (dot == std::string_view::npos)
            {
                if (auto const* const type = std::get_if<syntax::TypeDecl>(&statement->node);
                    type != nullptr && type->name.name == name)
                    return type->name.range;
            }
            else if (auto const* const module = std::get_if<syntax::ModuleDecl>(&statement->node);
                     module != nullptr && module->name.name == name.substr(0, dot))
            {
                return placeOfType(statementsOf(*module), name.substr(dot + 1));
            }
        }
        return std::nullopt;
    }

    /// Looks for the type with a name that a type is about.
    struct NamedTypeFinder
    {
        typedtree::TypeTable const& types; ///< Has the types.

        [[nodiscard]] typedtree::NamedType const* operator()(typedtree::TypeId id) const
        {
            return std::visit(*this, types[id]);
        }

        [[nodiscard]] typedtree::NamedType const* operator()(typedtree::NamedType const& type) const
        {
            return &type;
        }

        [[nodiscard]] typedtree::NamedType const* operator()(typedtree::FunctionType const& type) const
        {
            return (*this)(type.result);
        }

        [[nodiscard]] typedtree::NamedType const* operator()(typedtree::ResultType const& type) const
        {
            return (*this)(type.ok);
        }

        /// The other types with one part: options, lists and so on.
        template <typename Type>
        [[nodiscard]] typedtree::NamedType const* operator()(Type const& type) const
        {
            if constexpr (requires { type.value; })
                return (*this)(type.value);
            else if constexpr (requires { type.element; })
                return (*this)(type.element);
            else
                return nullptr;
        }
    };

    /// @return The type of the name or else of the expression or pattern at a place.
    [[nodiscard]] std::optional<Scheme> typeAt(Analysis const& analysis, SourcePosition position)
    {
        if (auto const* const name = analysis.nameAt(position))
        {
            if (name->node)
                if (auto type = analysis.typeOf(*name->node))
                    return type;
            return shownTypeOf(analysis, *name->symbol);
        }
        auto const nodes = analysis.nodesAt(position);
        return nodes.empty()
                   ? std::nullopt
                   : std::visit([&](auto const* node) { return analysis.typeOf(node->id); }, nodes.back());
    }
} // namespace

std::optional<DefinitionPlace> definitionAt(Analysis const& analysis, SourcePosition position)
{
    auto const* const name = analysis.nameAt(position);
    return name == nullptr ? std::nullopt : name->symbol->definition;
}

std::optional<DefinitionPlace> typeDefinitionAt(Analysis const& analysis, SourcePosition position)
{
    if (auto const* const name = analysis.nameAt(position);
        name != nullptr && name->symbol->kind == SymbolKind::Type)
        return name->symbol->definition;
    auto const type = typeAt(analysis, position);
    if (!type)
        return std::nullopt;
    auto const* const named = NamedTypeFinder { type->types }(type->type);
    if (named == nullptr)
        return std::nullopt;
    auto const inFile = [&](std::filesystem::path const& path) {
        return [&path](SourceRange const& range) {
            return DefinitionPlace { .file = path, .range = range };
        };
    };
    if (named->module.empty())
        return placeOfType(analysis.tree().statements, named->name).transform(inFile(analysis.path()));
    auto const& modules = analysis.modules().modules;
    auto const module = std::ranges::find(modules, named->module, &ImportedModule::name);
    if (module == modules.end())
        return std::nullopt;
    return placeOfType(module->file.statements, named->name).transform(inFile(module->path));
}

std::vector<ModuleLink> moduleLinksOf(Analysis const& analysis)
{
    auto const& graph = analysis.modules();
    auto links = std::vector<ModuleLink> {};
    auto const add = [&](syntax::Identifier const& name) {
        if (auto const found = graph.imports.find(name.name); found != graph.imports.end())
            links.push_back({ .range = name.range, .file = graph.modules[found->second].path });
    };
    forEachNode(analysis.tree(), [&](auto const& node) {
        if constexpr (std::is_same_v<std::remove_cvref_t<decltype(node)>, syntax::Stmt>)
        {
            if (auto const* const import = std::get_if<syntax::ImportStmt>(&node.node))
                add(import->module);
            if (auto const* const open = std::get_if<syntax::OpenStmt>(&node.node))
                add(open->module);
        }
    });
    return links;
}

} // namespace endo::ide
