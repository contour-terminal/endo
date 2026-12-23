// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/Analysis.hpp>
#include <frontend/AnalysisNames.hpp>
#include <frontend/check/Exhaustiveness.hpp>
#include <frontend/check/FileKind.hpp>
#include <frontend/check/Resolver.hpp>
#include <frontend/check/Rules.hpp>
#include <frontend/check/TreeUses.hpp>
#include <frontend/syntax/Parser.hpp>

namespace endo::frontend
{

struct Analysis::Data
{
    SourceLines lines;
    AnalysedFile file;
    std::vector<Diagnostic> diagnostics;
    AnalysedNames names;
    Catalogue const& catalogue;
};

namespace
{
    /// @param imports Modules by their names in a file.
    /// @param interfaces What the modules of the program offer.
    /// @return What these modules offer.
    [[nodiscard]] ModuleExports exportsOf(
        ModuleImports const& imports, std::vector<std::shared_ptr<ModuleInterface const>> const& interfaces)
    {
        auto exports = ModuleExports {};
        for (auto const& [name, index]: imports)
            exports.emplace(name, interfaces[index]);
        return exports;
    }

    /// @return Whether two lists of diagnostics are equal.
    [[nodiscard]] bool areEqual(std::span<Diagnostic const> left, std::span<Diagnostic const> right)
    {
        auto const parts = [](Diagnostic const& each) {
            return std::tie(each.severity, each.message, each.file, each.range, each.hint);
        };
        return std::ranges::equal(left, right, {}, parts, parts);
    }

    // {{{ Places

    /// Where a place is, seen from a range.
    enum class Touch : uint8_t
    {
        None,    ///< Elsewhere.
        End,     ///< Directly behind it.
        Covered, ///< In front of one of its characters.
    };

    [[nodiscard]] Touch touchOf(SourceRange const& range, SourcePosition position) noexcept
    {
        if (position < startOf(range) || position > endOf(range))
            return Touch::None;
        return position == endOf(range) ? Touch::End : Touch::Covered;
    }

    /// Finds the node at a place among those that stand side by side.
    class NodePicker
    {
      public:
        explicit NodePicker(SourcePosition position): _position { position } {}

        template <typename Node>
        void operator()(Node const& node)
        {
            auto const touch = touchOf(node.range, _position);
            if (touch == Touch::None || touch < _touch)
                return;
            _touch = touch;
            _node = &node;
        }

        [[nodiscard]] std::optional<NodeRef> const& node() const noexcept { return _node; }

      private:
        SourcePosition _position;
        Touch _touch = Touch::None;
        std::optional<NodeRef> _node;
    };

    // }}}
    // {{{ Types

    /// Copies a type with its parts into another table.
    [[nodiscard]] typedtree::TypeId copyInto(typedtree::TypeTable& target,
                                             typedtree::TypeTable const& types,
                                             typedtree::TypeId id,
                                             std::map<typedtree::TypeId, typedtree::TypeId>& known)
    {
        if (auto const found = known.find(id); found != known.end())
            return found->second;
        auto const parts =
            typedtree::partsOf(types[id])
            | std::views::transform([&](auto part) { return copyInto(target, types, part, known); })
            | std::ranges::to<std::vector>();
        auto const copy = target.intern(withParts(types[id], parts));
        known.emplace(id, copy);
        return copy;
    }

    /// @return The type of an expression or pattern of a file, without limits; nothing if it is not known.
    [[nodiscard]] std::optional<Scheme> typeAt(TypedFile const& file, syntax::NodeId node)
    {
        auto const type = file.typeOf.find(node);
        if (type == file.typeOf.end())
            return std::nullopt;
        auto scheme = Scheme {};
        auto known = std::map<typedtree::TypeId, typedtree::TypeId> {};
        scheme.type = copyInto(scheme.types, file.types, type->second, known);
        return scheme;
    }

    /// Numbers the variables of a type like those of a Scheme.
    /// @param variables The variables in the order that they get.
    /// @return The type; nothing if it has others too, which belong to a function around it.
    [[nodiscard]] std::optional<Scheme> renumbered(Scheme const& scheme,
                                                   std::vector<uint32_t> const& variables)
    {
        auto result = Scheme {};
        auto ids = std::map<typedtree::TypeId, typedtree::TypeId> {};
        // The parts of a type stand in front of it.
        for (auto const id:
             std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(scheme.types.size()))
                 | std::views::transform([](uint32_t each) { return typedtree::TypeId { each }; }))
        {
            auto type = scheme.types[id];
            if (auto* const variable = std::get_if<typedtree::TypeVariable>(&type))
            {
                auto const found = std::ranges::find(variables, variable->index);
                if (found == variables.end())
                    return std::nullopt;
                variable->index = static_cast<uint32_t>(found - variables.begin());
            }
            auto const parts = typedtree::partsOf(type)
                               | std::views::transform([&](auto part) { return ids.at(part); })
                               | std::ranges::to<std::vector>();
            ids.emplace(id, result.types.intern(withParts(std::move(type), parts)));
        }
        result.type = ids.at(scheme.type);
        return result;
    }

    /// @return The type of a function or value, at the pattern that defines it.
    [[nodiscard]] std::optional<Scheme> definedTypeAt(TypedFile const& file, syntax::NodeId pattern)
    {
        auto scheme = typeAt(file, pattern);
        auto const generics = file.generics.find(pattern);
        if (!scheme || generics == file.generics.end())
            return scheme;
        if (auto own = renumbered(*scheme, generics->second.variables))
        {
            own->variables = generics->second.limits;
            return own;
        }
        // Those of a function around it come first, and their limits are not its own.
        for (auto const& [variable, limits]:
             std::views::zip(generics->second.variables, generics->second.limits))
        {
            if (scheme->variables.size() <= variable)
                scheme->variables.resize(std::size_t { variable } + 1);
            scheme->variables[variable] = limits;
        }
        return scheme;
    }

    /// @return What a module of the program offers; null if there is none of that name.
    [[nodiscard]] ModuleInterface const* interfaceNamed(AnalysedFile const& file, std::string_view name)
    {
        auto const found = std::ranges::find(
            file.interfaces, name, [](auto const& module) -> std::string const& { return module->name; });
        return found == file.interfaces.end() ? nullptr : found->get();
    }

    /// Finds the types of symbols.
    class SymbolTypes
    {
      public:
        SymbolTypes(AnalysedFile const& file, AnalysedNames const& names, Catalogue const& catalogue):
            _file { file }, _names { names }, _catalogue { catalogue }
        {
        }

        [[nodiscard]] std::optional<Scheme> operator()(Symbol const& symbol) const
        {
            if (symbol.kind == SymbolKind::Field)
                return fieldType(symbol);
            if (!symbol.target)
                return std::nullopt;
            return std::visit([&](auto const& ref) { return typeOf(symbol, ref); }, *symbol.target);
        }

      private:
        [[nodiscard]] std::optional<Scheme> typeOf(Symbol const& symbol, LocalRef const& /*ref*/) const
        {
            if (!symbol.definition)
                return std::nullopt;
            auto const found =
                std::ranges::lower_bound(_names.names, symbol.definition->range, {}, &NameAt::range);
            if (found == _names.names.end() || found->symbol != &symbol || !found->node)
                return std::nullopt;
            return definedTypeAt(_file.typed, *found->node);
        }

        [[nodiscard]] std::optional<Scheme> typeOf(Symbol const& symbol, TopLevelRef const& ref) const
        {
            auto const& binding = _file.typed.resolved.bindings[static_cast<std::size_t>(ref.binding)];
            // Exports have only the last definition of a name, but the pattern of a property is its `get`.
            if (symbol.kind != SymbolKind::Property)
                return definedTypeAt(_file.typed, binding.node);
            auto const type = _file.typed.exports.find(binding.name);
            return type == _file.typed.exports.end() ? std::nullopt : std::optional { type->second };
        }

        [[nodiscard]] std::optional<Scheme> typeOf(Symbol const& /*symbol*/, ImportRef const& ref) const
        {
            auto const* const module = interfaceNamed(_file, ref.module);
            if (module == nullptr)
                return std::nullopt;
            auto const value = module->values.find(ref.name);
            return value == module->values.end() ? std::nullopt : value->second.type;
        }

        [[nodiscard]] std::optional<Scheme> typeOf(Symbol const& /*symbol*/, BuiltinRef const& ref) const
        {
            auto const* const function = _catalogue.findFunction(ref.name);
            return function == nullptr ? std::nullopt : std::optional { function->type };
        }

        [[nodiscard]] std::optional<Scheme> typeOf(Symbol const& /*symbol*/, CaseRef const& ref) const
        {
            auto const* const parts = partsOf(ref.type);
            auto const* const cases =
                parts == nullptr ? nullptr : std::get_if<std::vector<CaseParts>>(&parts->definition);
            if (cases == nullptr)
                return std::nullopt;
            auto const found = std::ranges::find(*cases, ref.name, &CaseParts::name);
            return found == cases->end() ? std::nullopt : found->make;
        }

        /// Types and what only conditions can use have none.
        template <typename Ref>
        [[nodiscard]] std::optional<Scheme> typeOf(Symbol const& /*symbol*/, Ref const& /*ref*/) const
        {
            return std::nullopt;
        }

        [[nodiscard]] std::optional<Scheme> fieldType(Symbol const& symbol) const
        {
            if (!symbol.owner)
                return std::nullopt;
            auto const* const parts = partsOf(*symbol.owner);
            auto const* const fields =
                parts == nullptr ? nullptr : std::get_if<std::vector<TypePart>>(&parts->definition);
            if (fields == nullptr)
                return std::nullopt;
            auto const found = std::ranges::find(*fields, symbol.name, &TypePart::name);
            return found == fields->end() ? std::nullopt : found->type;
        }

        /// @return What a type is made of; null if it is not known, or built in.
        [[nodiscard]] TypeParts const* partsOf(TypeRef const& type) const
        {
            if (type.module.empty())
            {
                auto const own = _file.typed.declared.find(type.name);
                return own == _file.typed.declared.end() ? nullptr : &own->second;
            }
            auto const* const module = interfaceNamed(_file, type.module);
            if (module == nullptr)
                return nullptr;
            auto const found = module->types.find(type.name);
            return found == module->types.end() || !found->second.parts ? nullptr : &*found->second.parts;
        }

        AnalysedFile const& _file;
        AnalysedNames const& _names;
        Catalogue const& _catalogue;
    };

    // }}}
} // namespace

Analysis::Analysis(std::unique_ptr<Data const> data) noexcept: _data { std::move(data) }
{
}

Analysis::Analysis(Analysis&&) noexcept = default;
Analysis& Analysis::operator=(Analysis&&) noexcept = default;
Analysis::~Analysis() = default;

std::filesystem::path const& Analysis::path() const noexcept
{
    return _data->file.path;
}

SourceLines const& Analysis::lines() const noexcept
{
    return _data->lines;
}

std::span<Diagnostic const> Analysis::diagnostics() const noexcept
{
    return _data->diagnostics;
}

syntax::File const& Analysis::tree() const noexcept
{
    return _data->file.typed.resolved.file;
}

TypedFile const& Analysis::typed() const noexcept
{
    return _data->file.typed;
}

ImportGraph const& Analysis::modules() const noexcept
{
    return _data->file.modules;
}

ModuleExports const& Analysis::imported() const noexcept
{
    return _data->file.imported;
}

ModuleInterface const* Analysis::moduleNamed(std::string_view name) const
{
    return interfaceNamed(_data->file, name);
}

std::vector<NodeRef> Analysis::nodesAt(SourcePosition position) const
{
    auto nodes = std::vector<NodeRef> {};
    auto roots = NodePicker { position };
    for (auto const& statement: tree().statements)
        roots(*statement);
    auto next = roots.node();
    while (next)
    {
        nodes.push_back(*next);
        auto below = NodePicker { position };
        std::visit(
            [&](auto const* node) { syntax::forEachChild(*node, [&](auto const& child) { below(child); }); },
            *next);
        next = below.node();
    }
    return nodes;
}

NameAt const* Analysis::nameAt(SourcePosition position) const
{
    auto const& names = _data->names.names;
    auto const start = [](NameAt const& name) {
        return startOf(name.range);
    };
    // Names do not overlap, so the last one that starts here or before is the only one that can count.
    auto const behind = std::ranges::upper_bound(names, position, {}, start);
    if (behind == names.begin() || touchOf(std::prev(behind)->range, position) == Touch::None)
        return nullptr;
    return &*std::ranges::lower_bound(names, start(*std::prev(behind)), {}, start);
}

std::span<NameAt const> Analysis::names() const noexcept
{
    return _data->names.names;
}

std::span<Symbol const> Analysis::symbols() const noexcept
{
    return _data->names.symbols;
}

std::optional<Scheme> Analysis::typeOf(syntax::NodeId node) const
{
    return typeAt(_data->file.typed, node);
}

std::optional<Scheme> Analysis::typeOf(Symbol const& symbol) const
{
    return SymbolTypes { _data->file, _data->names, _data->catalogue }(symbol);
}

Analyzer::Analyzer(Catalogue const& catalogue, ModuleSource& modules):
    _catalogue { catalogue }, _modules { modules }
{
}

/// Finds out what a module offers, unless that is known. Its errors are added to its own diagnostics.
std::shared_ptr<ModuleInterface const> Analyzer::check(ImportedModule& module, ModuleExports imported)
{
    auto const reported = module.diagnostics.all();
    if (auto const found = _checked.find(module.path); found != _checked.end())
    {
        auto const& known = found->second;
        if (known.name == module.name && known.source == module.source && known.imported == imported
            && areEqual(known.loading, reported))
        {
            module.diagnostics = known.diagnostics;
            return known.interface;
        }
    }

    auto loading = std::vector<Diagnostic> { reported.begin(), reported.end() };
    auto names = resolve(
        std::move(module.file), typedtree::FileKind::Module, _catalogue, imported, module.diagnostics);
    auto typed = infer(std::move(names), _catalogue, imported, module.diagnostics);
    auto interface = std::make_shared<ModuleInterface const>(interfaceOf(typed, module.name, imported));
    module.file = std::move(typed.resolved.file);
    ++_checkedModules;
    _checked.insert_or_assign(module.path,
                              CheckedModule { .name = module.name,
                                              .source = module.source,
                                              .loading = std::move(loading),
                                              .imported = std::move(imported),
                                              .diagnostics = module.diagnostics,
                                              .interface = interface });
    return interface;
}

/// Takes all steps from the source to the types and rules, here and nowhere else.
AnalysedFile Analyzer::check(std::filesystem::path path, std::string source, Diagnostics& diagnostics)
{
    auto file = syntax::parse(std::move(source), pathForMessage(path), diagnostics);
    auto graph = loadImports(file, path, _modules, diagnostics);
    auto interfaces = std::vector<std::shared_ptr<ModuleInterface const>> {};
    for (auto& module: graph.modules)
        interfaces.push_back(check(module, exportsOf(module.imports, interfaces)));
    auto imported = exportsOf(graph.imports, interfaces);
    auto names = resolve(std::move(file), fileKindOf(path), _catalogue, imported, diagnostics);
    auto typed = infer(std::move(names), _catalogue, imported, diagnostics);
    checkExhaustiveness(typed, diagnostics);
    checkRules(typed, _catalogue, diagnostics);
    return { .path = std::move(path),
             .typed = std::move(typed),
             .modules = std::move(graph),
             .interfaces = std::move(interfaces),
             .imported = std::move(imported) };
}

Analysis Analyzer::analyze(std::filesystem::path path, std::string source)
{
    auto diagnostics = Diagnostics { pathForMessage(path) };
    auto lines = SourceLines { source };
    auto file = check(std::move(path), std::move(source), diagnostics);
    auto names = namesIn(file, _catalogue);
    auto const all = diagnostics.all();
    return Analysis { std::make_unique<Analysis::Data const>(
        std::move(lines),
        std::move(file),
        std::vector<Diagnostic> { all.begin(), all.end() },
        std::move(names),
        _catalogue) };
}

} // namespace endo::frontend
