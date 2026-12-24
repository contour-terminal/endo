// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <map>
#include <ranges>
#include <utility>
#include <variant>

#include <frontend/syntax/LostNames.hpp>
#include <ide/CallHierarchy.hpp>
#include <ide/TreeWalk.hpp>

namespace endo::ide
{

using namespace frontend;

namespace
{
    /// @return Whether something runs code of its own when it is used.
    [[nodiscard]] bool isCalled(Analysis const& analysis, Symbol const& symbol)
    {
        if (symbol.kind == SymbolKind::Function || symbol.kind == SymbolKind::Property)
            return true;
        if (symbol.kind != SymbolKind::Local && symbol.kind != SymbolKind::Value)
            return false;
        auto const type = analysis.typeOf(symbol);
        return type && std::holds_alternative<typedtree::FunctionType>(type->types[type->type]);
    }

    /// A definition with its name.
    struct Named
    {
        SourceRange name;  ///< The name.
        SourceRange whole; ///< The definition.
    };

    /// @return All functions and properties of a file, and the values of its top level, each in front of
    /// those
    ///         inside of it.
    [[nodiscard]] std::vector<Named> definitionsIn(syntax::File const& file)
    {
        auto result = std::vector<Named> {};
        forEachNode(file, [&](auto const& node) {
            if constexpr (std::is_same_v<std::remove_cvref_t<decltype(node)>, syntax::Stmt>)
            {
                if (auto const* const property = std::get_if<syntax::PropertyDecl>(&node.node))
                    result.push_back({ .name = property->name.range, .whole = node.range });
                auto const* const let = std::get_if<syntax::Let>(&node.node);
                if (let == nullptr)
                    return;
                for (auto const& binding: let->bindings)
                    if (std::holds_alternative<syntax::NamePattern>(binding.target->node))
                        result.push_back({ .name = binding.target->range,
                                           .whole = let->bindings.size() == 1 ? node.range : binding.range });
            }
        });
        return result;
    }

    [[nodiscard]] bool isInside(SourceRange const& inner, SourceRange const& outer)
    {
        return startOf(outer) <= startOf(inner) && endOf(inner) <= endOf(outer);
    }

    /// @return The definition that has its name at a place; the name alone if it is something else, such as a
    ///         parameter.
    [[nodiscard]] SourceRange wholeOf(syntax::File const& file, SourceRange const& name)
    {
        auto const all = definitionsIn(file);
        auto const found = std::ranges::find(all, name, &Named::name);
        return found == all.end() ? name : found->whole;
    }

    [[nodiscard]] std::optional<CallItem> itemOf(Analysis const& analysis, Symbol const& symbol)
    {
        if (!symbol.definition || !isWritten(symbol.name) || !isCalled(analysis, symbol))
            return std::nullopt;
        auto const& modules = analysis.modules().modules;
        auto const& place = *symbol.definition;
        auto const module = std::ranges::find(modules, place.file, &ImportedModule::path);
        auto const isImported = place.file != analysis.path() && module != modules.end();
        return CallItem { .name = symbol.name,
                          .kind = symbol.kind,
                          .place = place,
                          .definition = wholeOf(isImported ? module->file : analysis.tree(), place.range) };
    }

    /// @return The statements at the top level of a file.
    [[nodiscard]] CallItem itemOfFile(ProjectFile const& file)
    {
        auto const start = SourceRange { .line = 1, .column = 1, .endLine = 1, .endColumn = 1 };
        return { .name = {},
                 .kind = SymbolKind::Module,
                 .place = { .file = file.path, .range = start },
                 .definition = start };
    }
} // namespace

std::optional<CallItem> callItemAt(Analysis const& analysis, SourcePosition position)
{
    auto const* const name = analysis.nameAt(position);
    return name == nullptr ? std::nullopt : itemOf(analysis, *name->symbol);
}

std::vector<CallLink> callersOf(std::span<ProjectFile const> files,
                                CallItem const& item,
                                ModuleSource const& modules)
{
    auto result = std::vector<CallLink> {};
    for (auto const& [index, occurrences]: occurrencesIn(files, SymbolKey { item.place, item.kind, modules }))
    {
        auto const& file = files[index];
        // By the name of the caller, so that the calls of one are together.
        auto callers = std::map<std::optional<SourceRange>, CallLink> {};
        auto const definitions = definitionsIn(file.analysis->tree());
        for (auto const& occurrence: occurrences)
        {
            if (occurrence.kind == OccurrenceKind::Definition)
                continue;
            auto caller = std::optional<CallItem> {};
            for (auto const& definition: definitions)
                if (isInside(occurrence.range, definition.whole))
                    if (auto const* const name = file.analysis->nameAt(startOf(definition.name));
                        name != nullptr && name->range == definition.name
                        && isCalled(*file.analysis, *name->symbol))
                        caller = CallItem { .name = name->symbol->name,
                                            .kind = name->symbol->kind,
                                            .place = { .file = file.path, .range = definition.name },
                                            .definition = definition.whole };
            auto const key = caller.transform([](CallItem const& each) { return each.place.range; });
            auto const [link, isNew] = callers.try_emplace(key);
            if (isNew)
                link->second.item = caller ? *std::move(caller) : itemOfFile(file);
            link->second.calls.push_back(occurrence.range);
        }
        result.append_range(callers | std::views::values);
    }
    return result;
}

std::vector<CallLink> calleesOf(Analysis const& analysis, CallItem const& item)
{
    auto result = std::vector<CallLink> {};
    auto known = std::map<Symbol const*, std::size_t> {};
    for (auto const& name: analysis.names())
    {
        if (name.role == NameRole::Definition || !isInside(name.range, item.definition))
            continue;
        auto found = known.find(name.symbol);
        if (found == known.end())
        {
            auto callee = itemOf(analysis, *name.symbol);
            if (!callee)
                continue;
            found = known.emplace(name.symbol, result.size()).first;
            result.push_back({ .item = *std::move(callee), .calls = {} });
        }
        result[found->second].calls.push_back(name.range);
    }
    return result;
}

} // namespace endo::ide
