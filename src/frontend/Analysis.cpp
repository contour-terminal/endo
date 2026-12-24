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
#include <frontend/AnalysisEffects.hpp>
#include <frontend/AnalysisNames.hpp>
#include <frontend/AnalysisOwners.hpp>
#include <frontend/check/TreeUses.hpp>

namespace endo::frontend
{

struct Analysis::Data
{
    /// Finds the names in a file.
    Data(AnalysedFile checked, Catalogue const& builtins):
        lines { std::move(checked.examined.source) },
        file { std::move(checked) },
        names { namesIn(file, builtins) },
        catalogue { builtins }
    {
    }

    Data(Data const&) = delete;
    Data(Data&&) = delete;
    Data& operator=(Data const&) = delete;
    Data& operator=(Data&&) = delete;

    /// Each interface owns those that it refers to. A chain of imports can be longer than the calls of
    /// destructors that fit on the stack, so the last one goes first.
    ~Data()
    {
        file.examined.imported.clear();
        while (!file.interfaces.empty())
            file.interfaces.pop_back();
    }

    SourceLines lines;
    AnalysedFile file;
    AnalysedNames names;
    Catalogue const& catalogue;
};

namespace
{
    /// @return What each module of a program offers, see AnalysedFile::interfaces.
    [[nodiscard]] std::vector<std::shared_ptr<ModuleInterface const>> interfacesOf(ExaminedFile const& file)
    {
        // An interface has those of the modules that it imports, and these theirs.
        auto found = std::map<std::string_view, std::shared_ptr<ModuleInterface const>> {};
        auto open = file.imported | std::views::values | std::ranges::to<std::vector>();
        while (!open.empty())
        {
            auto const next = std::move(open.back());
            open.pop_back();
            if (found.try_emplace(next->name, next).second)
                open.append_range(next->imports);
        }
        return file.modules.modules | std::views::transform([&](ImportedModule const& module) {
                   auto const known = found.find(module.name);
                   return known == found.end() ? nullptr : known->second;
               })
               | std::ranges::to<std::vector>();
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
        auto const& modules = file.examined.modules.modules;
        auto const found = std::ranges::find(modules, name, &ImportedModule::name);
        return found == modules.end()
                   ? nullptr
                   : file.interfaces[static_cast<std::size_t>(found - modules.begin())].get();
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
            return definedTypeAt(_file.examined.typed, *found->node);
        }

        [[nodiscard]] std::optional<Scheme> typeOf(Symbol const& symbol, TopLevelRef const& ref) const
        {
            auto const& binding =
                _file.examined.typed.resolved.bindings[static_cast<std::size_t>(ref.binding)];
            // Exports have only the last definition of a name.
            auto type = definedTypeAt(_file.examined.typed, binding.node);
            if (symbol.kind != SymbolKind::Property || !type)
                return type;
            // That of a property is what its `get` gives or its `set` takes.
            auto const* const half = std::get_if<typedtree::FunctionType>(&type->types[type->type]);
            if (half == nullptr)
                return std::nullopt;
            type->type = binding.kind == BindingKind::Getter ? half->result : half->parameter;
            return type;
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
                auto const own = _file.examined.typed.declared.find(type.name);
                return own == _file.examined.typed.declared.end() ? nullptr : &own->second;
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
    return _data->file.examined.diagnostics;
}

syntax::File const& Analysis::tree() const noexcept
{
    return _data->file.examined.typed.resolved.file;
}

TypedFile const& Analysis::typed() const noexcept
{
    return _data->file.examined.typed;
}

ImportGraph const& Analysis::modules() const noexcept
{
    return _data->file.examined.modules;
}

ModuleExports const& Analysis::imported() const noexcept
{
    return _data->file.examined.imported;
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
    return typeAt(_data->file.examined.typed, node);
}

std::optional<Scheme> Analysis::typeOf(Symbol const& symbol) const
{
    return SymbolTypes { _data->file, _data->names, _data->catalogue }(symbol);
}

EffectChecks Analysis::effectChecks() const noexcept
{
    return _data->file.examined.effects;
}

SymbolFacts Analysis::factsOf(Symbol const& symbol) const
{
    return effectChecks() == EffectChecks::On ? factsOfSymbol(*this, _data->catalogue, symbol)
                                              : SymbolFacts {};
}

std::vector<std::string> Analysis::ownersOf(Symbol const& symbol,
                                            std::span<std::string const> parameters) const
{
    return ownersOfSymbol(*this, _data->file.examined.ownership, _data->catalogue, symbol, parameters);
}

Analyzer::Analyzer(Catalogue const& catalogue, ModuleSource& modules, EffectChecks effects):
    _catalogue { catalogue }, _modules { modules }, _checker { catalogue, _modules, effects }
{
}

Analysis analysisOf(ExaminedFile examined, std::filesystem::path path, Catalogue const& catalogue)
{
    auto interfaces = interfacesOf(examined);
    return Analysis { std::make_unique<Analysis::Data const>(
        AnalysedFile {
            .path = std::move(path), .examined = std::move(examined), .interfaces = std::move(interfaces) },
        catalogue) };
}

Analysis Analyzer::analyze(std::filesystem::path path, std::string source)
{
    auto examined = _checker.examine(std::move(source), path);
    return analysisOf(std::move(examined), std::move(path), _catalogue);
}

} // namespace endo::frontend
