// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <ranges>
#include <span>
#include <variant>

#include <frontend/DocComment.hpp>
#include <frontend/catalogue/LibraryFile.hpp>
#include <frontend/check/FileNames.hpp>
#include <frontend/syntax/LostNames.hpp>
#include <frontend/syntax/Natives.hpp>
#include <frontend/syntax/Parser.hpp>
#include <ide/Documentation.hpp>

namespace endo::ide
{

using namespace frontend;

namespace
{
    /// @return The text of the `///` lines directly above a line.
    [[nodiscard]] std::string textAbove(SourceLines const& lines, uint32_t line)
    {
        auto result = std::string {};
        for (auto text: docCommentAbove(lines, line))
        {
            text.remove_prefix(DocCommentMark.size());
            if (text.starts_with(' '))
                text.remove_prefix(1);
            result.append(result.empty() ? "" : "\n").append(text);
        }
        return result;
    }

    /// The words and signs that can stand on a line in front of what it defines.
    constexpr auto DefinitionStarts = std::to_array<std::string_view>({
        "let",
        "and",
        "rec",
        "mut",
        "use",
        "manual",
        "private",
        "export",
        "type",
        "module",
        "|",
    });

    /// @return Whether a line defines a name before anything else, so that the comment above it is about that
    ///         name and not about a function that the name is a part of.
    [[nodiscard]] bool isFirstDefinition(SourceLines const& lines, SourceRange const& name)
    {
        auto const start = lines.offsetOf({ .line = name.line, .column = 1 });
        auto const front =
            std::string_view { lines.source() }.substr(start, lines.offsetOf(startOf(name)) - start);
        return std::ranges::all_of(front | std::views::split(' '), [](auto const& part) {
            auto const word = std::string_view { part };
            return word.empty() || std::ranges::contains(DefinitionStarts, word);
        });
    }

    [[nodiscard]] std::vector<std::string> namesOf(std::optional<syntax::EffectList> const& uses)
    {
        if (!uses)
            return {};
        return uses->effects | std::views::transform(&syntax::Effect::name) | std::ranges::to<std::vector>();
    }

    /// @return The names of the parameters of a function, see Documentation::parameters; none for a value.
    [[nodiscard]] std::vector<std::string> parametersOf(syntax::Binding const& binding)
    {
        // With a type, that one counts, and it has no names.
        auto const* const lambda = binding.parameters.empty() && !binding.type
                                       ? std::get_if<syntax::Lambda>(&binding.body->node)
                                       : nullptr;
        auto const nameOf = [](syntax::Parameter const& parameter) {
            auto const* const name = std::get_if<syntax::NamePattern>(&parameter.pattern->node);
            return name == nullptr ? std::string {} : name->name;
        };
        return (lambda == nullptr ? binding.parameters : lambda->parameters) | std::views::transform(nameOf)
               | std::ranges::to<std::vector>();
    }

    /// @return A part of a source as it is written.
    [[nodiscard]] std::string textIn(SourceLines const& lines, SourceRange const& range)
    {
        auto const start = lines.offsetOf(startOf(range));
        return lines.source().substr(start, lines.offsetOf(endOf(range)) - start);
    }

    /// Finds the definition of a name among the nodes around it.
    class DefinitionFinder
    {
      public:
        DefinitionFinder(SourceLines const& lines, SourceRange name): _lines { lines }, _name { name } {}

        template <typename Node>
        void operator()(Node const& node)
        {
            if (startOf(_name) < startOf(node.range) || endOf(node.range) < endOf(_name))
                return;
            if constexpr (std::is_same_v<Node, syntax::Stmt>)
                look(node);
            syntax::forEachChild(node, [this](auto const& child) { (*this)(child); });
        }

        [[nodiscard]] Documentation result() &&
        {
            if (isFirstDefinition(_lines, _name))
                _found.text = textAbove(_lines, _name.line);
            return std::move(_found);
        }

      private:
        void look(syntax::Stmt const& statement)
        {
            if (auto const* const let = std::get_if<syntax::Let>(&statement.node))
                for (auto const& binding: let->bindings)
                    if (binding.target->range == _name)
                    {
                        _found.effects = namesOf(binding.clauses.uses);
                        _found.parameters = parametersOf(binding);
                    }
            if (auto const* const type = std::get_if<syntax::TypeDecl>(&statement.node);
                type != nullptr && type->name.range == _name)
                _found.declaration = textIn(_lines, statement.range);
        }

        SourceLines const& _lines;
        SourceRange _name;
        Documentation _found;
    };

    [[nodiscard]] Documentation documentationIn(syntax::File const& file,
                                                SourceLines const& lines,
                                                SourceRange const& name)
    {
        auto finder = DefinitionFinder { lines, name };
        for (auto const& statement: file.statements)
            finder(*statement);
        return std::move(finder).result();
    }

    /// What is written in the library files.
    struct Library
    {
        std::map<std::string, Documentation, std::less<>> values; ///< By their names in the catalogue.
        std::map<std::string, Documentation, std::less<>> types;  ///< By their names.
    };

    /// Adds a file that describes functions of the runtime.
    void addNatives(Library& library, LibraryFile const& file)
    {
        auto diagnostics = Diagnostics { file.name };
        auto const natives = syntax::parseNatives(file.content, file.name, diagnostics);
        auto const lines = SourceLines { file.content };
        for (auto const& value: natives.values)
        {
            auto const* const function = std::get_if<syntax::FunctionType>(&value.type->node);
            library.values.emplace(
                value.name.name,
                Documentation {
                    .text = textAbove(lines, value.range.line),
                    .effects = function == nullptr ? std::vector<std::string> {} : namesOf(function->uses),
                    .declaration = {},
                    .parameters = function == nullptr
                                      ? std::vector<std::string> {}
                                      : function->parameters
                                            | std::views::transform(&syntax::FunctionTypeParameter::name)
                                            | std::ranges::to<std::vector>() });
        }
        for (auto const& type: natives.closedTypes)
            library.types.emplace(type.name.name,
                                  Documentation { .text = textAbove(lines, type.range.line),
                                                  .effects = {},
                                                  .declaration = "type " + type.name.name });
        for (auto const& statement: natives.types)
            if (auto const* const type = std::get_if<syntax::TypeDecl>(&statement->node))
                library.types.emplace(type->name.name,
                                      Documentation { .text = textAbove(lines, statement->range.line),
                                                      .effects = {},
                                                      .declaration = textIn(lines, statement->range) });
    }

    /// Adds the functions of statements that are written in Endo.
    /// @param module The inline modules around them, with a dot behind each.
    void addFunctions(Library& library,
                      std::string const& file,
                      SourceLines const& lines,
                      std::span<syntax::StmtPtr const> statements,
                      std::string const& module)
    {
        for (auto const& statement: statements)
        {
            if (auto const* const inner = std::get_if<syntax::ModuleDecl>(&statement->node))
                addFunctions(library, file, lines, statementsOf(*inner), module + inner->name.name + ".");
            auto const* const let = std::get_if<syntax::Let>(&statement->node);
            if (let == nullptr)
                continue;
            for (auto const& binding: let->bindings)
                if (auto const* const name = std::get_if<syntax::NamePattern>(&binding.target->node))
                    library.values.emplace(
                        libraryNameOf(file, module + name->name),
                        Documentation { .text = textAbove(lines, binding.target->range.line),
                                        .effects = namesOf(binding.clauses.uses),
                                        .declaration = {},
                                        .parameters = parametersOf(binding) });
        }
    }

    /// @return The library that is part of the program. It never changes, so it is read once.
    [[nodiscard]] Library const& builtInLibrary()
    {
        static auto const library = [] {
            auto result = Library {};
            for (auto const& file: embeddedLibraryFiles())
            {
                if (file.name.ends_with(".endoi"))
                {
                    addNatives(result, file);
                    continue;
                }
                auto diagnostics = Diagnostics { file.name };
                auto const parsed = syntax::parse(file.content, file.name, diagnostics);
                addFunctions(result, file.name, SourceLines { file.content }, parsed.statements, {});
            }
            return result;
        }();
        return library;
    }

    [[nodiscard]] Documentation const& entryOf(
        std::map<std::string, Documentation, std::less<>> const& entries, std::string_view name)
    {
        static auto const nothing = Documentation {};
        auto const found = entries.find(name);
        return found == entries.end() ? nothing : found->second;
    }
} // namespace

Documentation documentationOf(Analysis const& analysis, Symbol const& symbol)
{
    if (auto const& place = symbol.definition)
    {
        if (symbol.kind == SymbolKind::Module && place->file != analysis.path())
            return {};
        if (place->file == analysis.path())
            return documentationIn(analysis.tree(), analysis.lines(), place->range);
        auto const& modules = analysis.modules().modules;
        auto const module = std::ranges::find(modules, place->file, &ImportedModule::path);
        return module == modules.end()
                   ? Documentation {}
                   : documentationIn(module->file, SourceLines { module->source }, place->range);
    }
    if (!symbol.target)
        return {};
    if (auto const* const value = std::get_if<BuiltinRef>(&*symbol.target))
        return documentationOfBuiltin(value->name);
    if (auto const* const type = std::get_if<TypeRef>(&*symbol.target);
        type != nullptr && type->module == BuiltinModule)
        return documentationOfBuiltinType(type->name);
    return {};
}

Documentation const& documentationOfBuiltin(std::string_view name)
{
    return entryOf(builtInLibrary().values, name);
}

Documentation const& documentationOfBuiltinType(std::string_view name)
{
    return entryOf(builtInLibrary().types, name);
}

} // namespace endo::ide
