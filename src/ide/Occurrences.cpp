// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <ranges>
#include <unordered_set>
#include <utility>
#include <variant>

#include <frontend/check/FileKind.hpp>
#include <ide/Occurrences.hpp>
#include <ide/TreeWalk.hpp>

namespace endo::ide
{

using namespace frontend;

namespace
{
    /// @return The expressions that stand in front of a `<-`.
    [[nodiscard]] std::unordered_set<syntax::NodeId> assignedIn(syntax::File const& file)
    {
        auto result = std::unordered_set<syntax::NodeId> {};
        forEachNode(file, [&](auto const& node) {
            if constexpr (std::is_same_v<std::remove_cvref_t<decltype(node)>, syntax::Expr>)
                if (auto const* const binary = std::get_if<syntax::Binary>(&node.node);
                    binary != nullptr && binary->op == syntax::BinaryOp::Assign)
                    result.insert(binary->left->id);
        });
        return result;
    }

    [[nodiscard]] std::optional<DefinitionPlace> withCanonicalPath(std::optional<DefinitionPlace> place,
                                                                   ModuleSource const& files)
    {
        if (place)
            place->file = files.canonical(place->file);
        return place;
    }
} // namespace

std::vector<Occurrence> occurrencesOf(Analysis const& analysis, Symbol const& symbol)
{
    auto const assigned = assignedIn(analysis.tree());
    auto const kindOf = [&](NameAt const& name) {
        if (name.role == NameRole::Definition)
            return OccurrenceKind::Definition;
        return name.node && assigned.contains(*name.node) ? OccurrenceKind::Write : OccurrenceKind::Read;
    };
    return analysis.names() | std::views::filter([&](NameAt const& name) { return name.symbol == &symbol; })
           | std::views::transform(
               [&](NameAt const& name) { return Occurrence { .range = name.range, .kind = kindOf(name) }; })
           | std::ranges::to<std::vector>();
}

std::vector<Occurrence> occurrencesAt(Analysis const& analysis, SourcePosition position)
{
    auto const* const name = analysis.nameAt(position);
    return name == nullptr ? std::vector<Occurrence> {} : occurrencesOf(analysis, *name->symbol);
}

SymbolKey::SymbolKey(Symbol const& symbol, ModuleSource const& files):
    _files { &files },
    _name { symbol.name },
    _kind { symbol.kind },
    _target { symbol.target },
    _owner { symbol.owner },
    _definition { withCanonicalPath(symbol.definition, files) }
{
}

SymbolKey::SymbolKey(DefinitionPlace definition, SymbolKind kind, ModuleSource const& files):
    _files { &files }, _kind { kind }, _definition { withCanonicalPath(std::move(definition), files) }
{
}

bool SymbolKey::matches(Symbol const& symbol) const
{
    if (symbol.definition.has_value() != _definition.has_value())
        return false;
    // A value is one thing with one place, whether a file calls it a function or a value.
    if (_definition)
        return symbol.definition->range == _definition->range
               && (symbol.kind == SymbolKind::Module) == (_kind == SymbolKind::Module)
               && _files->canonical(symbol.definition->file) == _definition->file;
    return symbol.kind == _kind && symbol.name == _name && symbol.target == _target && symbol.owner == _owner;
}

Symbol const* SymbolKey::findIn(Analysis const& analysis) const
{
    auto const symbols = analysis.symbols();
    auto const found = std::ranges::find_if(symbols, [this](Symbol const& each) { return matches(each); });
    return found == symbols.end() ? nullptr : &*found;
}

std::optional<std::filesystem::path> SymbolKey::file() const
{
    return _definition ? std::optional { _definition->file } : std::nullopt;
}

bool isSeenByOthers(Symbol const& symbol, std::filesystem::path const& path)
{
    if (symbol.kind == SymbolKind::Local || symbol.kind == SymbolKind::Condition)
        return false;
    return !symbol.definition || symbol.definition->file != path
           || fileKindOf(path) == typedtree::FileKind::Module;
}

std::vector<FileOccurrences> occurrencesIn(std::span<ProjectFile const> files, SymbolKey const& key)
{
    auto result = std::vector<FileOccurrences> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, files.size()))
    {
        auto const& analysis = *files[index].analysis;
        if (auto const* const symbol = key.findIn(analysis))
            result.push_back({ .file = index, .occurrences = occurrencesOf(analysis, *symbol) });
    }
    return result;
}

} // namespace endo::ide
