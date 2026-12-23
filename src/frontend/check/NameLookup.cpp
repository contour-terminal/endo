// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/check/NameLookup.hpp>
#include <frontend/syntax/TokenCursor.hpp>

namespace endo::frontend
{

namespace
{
    constexpr auto LostNames = std::array { NameKind::Lost };
    constexpr auto Values = std::array { NameKind::Value };
    constexpr auto Modules = std::array { NameKind::Module };
    constexpr auto Types = std::array { NameKind::Type };
    constexpr auto Containers = std::array { NameKind::Module, NameKind::Type };
    constexpr auto Heads = std::array { NameKind::Value, NameKind::Module, NameKind::Type };

    /// @param entry A meaning of the first part of a name.
    /// @param parts The name.
    /// @return Whether the entry counts for this name: with `import Tools.Text` there is a module `Tools`,
    /// but
    ///         only for the names that start with `Tools.Text`.
    [[nodiscard]] bool isDefinedFor(NameEntry const& entry, std::span<std::string_view const> parts)
    {
        auto const* module = &entry;
        for (auto const part: parts.subspan(1))
        {
            if (module->kind != NameKind::Module || !module->inside->isOnlyPath())
                return true;
            module = module->inside->find(part, Modules, Audience::Module).entry;
            if (module == nullptr)
                return false;
        }
        return module->kind != NameKind::Module || !module->inside->isOnlyPath();
    }

    /// @return Whether a table would define a name if there were no errors.
    [[nodiscard]] bool isLostIn(NameTable const& table, std::string_view name)
    {
        return table.find(name, LostNames, Audience::Public).entry != nullptr;
    }

    /// Selects one of the meanings that a name has in one place.
    /// @param entries At least one.
    /// @param kinds The first of them that there is counts.
    [[nodiscard]] Lookup selected(std::span<NameEntry const* const> entries, std::span<NameKind const> kinds)
    {
        auto const& home = entries.front()->home;
        auto const other =
            std::ranges::find_if(entries, [&](NameEntry const* entry) { return entry->home != home; });
        if (other != entries.end())
            return { .result = LookupResult::Ambiguous, .entry = entries.front(), .other = *other };
        auto const kind = *std::ranges::find_if(
            kinds, [&](NameKind wanted) { return std::ranges::contains(entries, wanted, &NameEntry::kind); });
        auto const first = std::ranges::find(entries, kind, &NameEntry::kind);
        auto const second = std::ranges::find_if(first, entries.end(), [&](NameEntry const* entry) {
            return entry->kind == kind && !isSameDefinition(**first, *entry);
        });
        if (second != entries.end())
            return { .result = LookupResult::Ambiguous, .entry = *first, .other = *second };
        return { .result = LookupResult::Found, .entry = *first };
    }

    /// Looks for the meanings of the first part of a name.
    /// @param tables The tables of one place.
    [[nodiscard]] std::vector<NameEntry const*> meaningsIn(std::span<NameTable const* const> tables,
                                                           std::span<std::string_view const> parts,
                                                           std::span<NameKind const> kinds,
                                                           Audience audience)
    {
        auto entries = std::vector<NameEntry const*> {};
        for (auto const* const table: tables)
        {
            auto const found = table->all().find(parts.front());
            if (found == table->all().end())
                continue;
            for (auto const& entry: found->second)
                if (std::ranges::contains(kinds, entry.kind) && isVisible(entry, audience)
                    && isDefinedFor(entry, parts))
                    entries.push_back(&entry);
        }
        return entries;
    }
} // namespace

NameLookup::NameLookup(NameTable const& builtins, NameTable& file): _builtins { builtins }
{
    enter(file);
}

void NameLookup::enter(NameTable& module)
{
    _frames.push_back({ .own = &module, .opened = NameTable {}, .openTables = {}, .openModules = {} });
}

void NameLookup::leave()
{
    _frames.pop_back();
}

void NameLookup::open(NameTable const& module)
{
    auto& frame = _frames.back();
    if (module.isUnknown())
        frame.hasUnknownNames = true;
    if (!frame.openModules.insert(&module).second)
        return;
    if (frame.openTables.size() < MaxOpenTables)
        frame.openTables.push_back(&module);
    else
        frame.opened.addAll(module);
}

void NameLookup::open(NameTable const& module, std::string_view name)
{
    _frames.back().opened.addFrom(module, name);
}

Audience NameLookup::audienceFor(NameTable const& table) const
{
    return std::ranges::contains(_frames, &table, &Frame::own) ? Audience::Module : Audience::Public;
}

NameLookup::Place NameLookup::openedPlace(Audience audience) const
{
    auto place = Place { .tables = {}, .audience = audience };
    for (auto const& frame: _frames | std::views::reverse)
    {
        place.tables.push_back(&frame.opened);
        place.tables.append_range(frame.openTables);
    }
    return place;
}

/// @return The places of the table above find(), in that order.
std::vector<NameLookup::Place> NameLookup::places() const
{
    auto places = std::vector<Place> {};
    for (auto const& frame: _frames | std::views::reverse)
        places.push_back({ .tables = { frame.own }, .audience = Audience::Module });
    places.push_back(openedPlace(Audience::Public));
    places.push_back({ .tables = { &_builtins }, .audience = Audience::Public });
    return places;
}

/// @return Why there is no meaning of a name that no place defines.
Lookup NameLookup::explainMissing(std::string_view name, std::span<NameKind const> kinds) const
{
    auto const isValue = std::ranges::contains(kinds, NameKind::Value);
    if (isValue && std::ranges::any_of(_frames, [&](Frame const& frame) {
            return frame.own->later().contains(name);
        }))
        return { .result = LookupResult::Later };
    if (std::ranges::any_of(_frames, &Frame::hasUnknownNames))
        return { .result = LookupResult::Lost };
    auto const hidden =
        meaningsIn(openedPlace(Audience::Module).tables, std::array { name }, kinds, Audience::Module);
    if (!hidden.empty())
        return { .result = LookupResult::Private, .entry = hidden.front() };
    return { .result = LookupResult::Missing };
}

/// Finds the first place that defines a name, or the first part of one.
Lookup NameLookup::findFirst(std::span<std::string_view const> parts, std::span<NameKind const> kinds) const
{
    auto const name = parts.front();
    auto const isDotted = parts.size() > 1;
    auto const isValue = std::ranges::contains(kinds, NameKind::Value);
    auto const wanted = isDotted ? std::span { Heads }.subspan(isValue ? 0 : 1) : kinds;
    for (auto const& place: places())
    {
        auto entries = meaningsIn(place.tables, parts, wanted, place.audience);
        if (isValue && !isDotted)
            std::erase_if(entries, [](NameEntry const* entry) {
                return entry->kind == NameKind::Type && !isCallable(entry->form);
            });
        auto const isLost = [&](NameTable const* table) {
            return isLostIn(*table, name) || (place.audience == Audience::Module && table->isUnknown());
        };
        if (!entries.empty())
            return isDotted ? findMember(entries, parts, kinds) : selected(entries, kinds);
        if (std::ranges::any_of(place.tables, isLost))
            return { .result = LookupResult::Lost };
    }
    return explainMissing(name, isDotted ? wanted : kinds);
}

/// Looks for the other parts of a name in what its first part stands for.
/// @param heads What the first part stands for in one place; at least one.
Lookup NameLookup::findMember(std::span<NameEntry const* const> heads,
                              std::span<std::string_view const> parts,
                              std::span<NameKind const> kinds) const
{
    auto const head = selected(heads, Heads);
    if (head.result == LookupResult::Found && head.entry->kind == NameKind::Value)
        return head;
    auto result = std::optional<Lookup> {};
    for (auto const kind: Heads)
        for (auto const* const entry: heads)
            if (entry->kind == kind && (!result || result->result == LookupResult::Missing))
            {
                auto const found = kind == NameKind::Value ? Lookup { .result = LookupResult::Found }
                                                           : findBelow(*entry, parts, kinds, 1);
                if (!result || found.result != LookupResult::Missing)
                    result = found;
            }
    if (result->result == LookupResult::Lost)
        return *result;
    if (result->result == LookupResult::Missing)
        if (auto const* const builtin = _builtins.find(parts.front(), Modules, Audience::Public).entry)
            if (auto const found = findBelow(*builtin, parts, kinds, 1); found.result == LookupResult::Found)
                return found;
    return head.result == LookupResult::Ambiguous ? head : *result;
}

/// Looks for the rest of a name in a module or type.
/// @param head What the parts so far stand for.
/// @param used The number of these parts.
Lookup NameLookup::findBelow(NameEntry const& head,
                             std::span<std::string_view const> parts,
                             std::span<NameKind const> kinds,
                             std::size_t used) const
{
    auto const& table = *head.inside;
    auto const tables = std::array { &table };
    auto const rest = parts.subspan(used);
    auto const audience = audienceFor(table);
    auto const isValue = std::ranges::contains(kinds, NameKind::Value);
    // In front of the last part there can be a value with fields.
    auto const wanted = rest.size() == 1 ? kinds : std::span { Values }.first(isValue ? 1 : 0);
    auto const at = [&](Lookup found) {
        found.used = used + 1;
        found.module = &table;
        found.container = head.kind;
        return found;
    };
    if (auto const entries = meaningsIn(tables, rest.first(1), wanted, audience); !entries.empty())
        return at(selected(entries, wanted));
    if (table.isUnknown() || isLostIn(table, rest.front()))
        return at({ .result = LookupResult::Lost });

    auto failure = std::optional<Lookup> {};
    if (rest.size() > 1)
        for (auto const& kind: Containers)
            for (auto const* const inner: meaningsIn(tables, rest, { &kind, 1 }, audience))
            {
                auto const found = findBelow(*inner, parts, kinds, used + 1);
                if (found.result != LookupResult::Missing)
                    return found;
                if (!failure)
                    failure = found;
            }
    if (failure)
        return *failure;
    if (isValue && table.later().contains(rest.front()))
        return at({ .result = LookupResult::Later });
    if (auto const hidden = meaningsIn(tables, rest.first(1), wanted, Audience::Module); !hidden.empty())
        return at({ .result = LookupResult::Private, .entry = hidden.front() });
    return at({ .result = LookupResult::Missing });
}

Lookup NameLookup::find(std::span<std::string_view const> parts, std::span<NameKind const> kinds) const
{
    if (parts.size() > 1 || !std::ranges::contains(kinds, NameKind::Value))
        return findFirst(parts, kinds);
    auto const isFound = [](Lookup const& found) {
        return found.result == LookupResult::Found || found.result == LookupResult::Ambiguous;
    };
    auto const value = findFirst(parts, kinds);
    if (isFound(value) && (value.result == LookupResult::Ambiguous || value.entry->kind != NameKind::Type))
        return value;
    // The innermost type decides, also if it cannot be called.
    auto const type = std::ranges::contains(kinds, NameKind::Type) ? findFirst(parts, Types) : value;
    return isFound(type) ? type : value;
}

void NameLookup::consider(ClosestName& closest, std::span<NameKind const> kinds) const
{
    for (auto const& frame: _frames | std::views::reverse)
    {
        considerNames(closest, *frame.own, kinds, Audience::Module);
        considerNames(closest, frame.opened, kinds, Audience::Public);
        for (auto const* const table: frame.openTables)
            considerNames(closest, *table, kinds, Audience::Public);
    }
    considerNames(closest, _builtins, kinds, Audience::Public);
}

void considerNames(ClosestName& closest,
                   NameTable const& table,
                   std::span<NameKind const> kinds,
                   Audience audience)
{
    for (auto const& [name, entries]: table.all())
        if (auto const* const entry = table.find(name, kinds, audience).entry;
            entry != nullptr && isDefinedFor(*entry, std::array { std::string_view { name } }))
            closest.consider(name);
}

} // namespace endo::frontend
