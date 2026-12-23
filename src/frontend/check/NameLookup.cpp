// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <optional>
#include <ranges>
#include <set>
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

    /// Looks in one table. Nothing if the name is not there.
    [[nodiscard]] std::optional<Lookup> findIn(NameTable const& table,
                                               std::string_view name,
                                               std::span<NameKind const> kinds,
                                               Audience audience)
    {
        if (auto const match = table.find(name, kinds, audience); match.entry != nullptr)
            return Lookup { .result = match.other == nullptr ? LookupResult::Found : LookupResult::Ambiguous,
                            .entry = match.entry,
                            .other = match.other };
        if (table.isUnknown() || table.find(name, LostNames, audience).entry != nullptr)
            return Lookup { .result = LookupResult::Lost };
        return std::nullopt;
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

std::optional<Lookup> NameLookup::findOpened(Frame const& frame,
                                             std::string_view name,
                                             std::span<NameKind const> kinds,
                                             Audience audience)
{
    for (auto const& kind: kinds)
    {
        auto match = frame.opened.find(name, { &kind, 1 }, audience);
        for (auto const* const table: frame.openTables)
        {
            auto const more = table->find(name, { &kind, 1 }, audience);
            for (auto const* const entry: { more.entry, more.other })
                if (entry != nullptr && match.entry == nullptr)
                    match.entry = entry;
                else if (entry != nullptr && match.other == nullptr
                         && !isSameDefinition(*match.entry, *entry))
                    match.other = entry;
        }
        if (match.entry != nullptr)
            return Lookup { .result = match.other == nullptr ? LookupResult::Found : LookupResult::Ambiguous,
                            .entry = match.entry,
                            .other = match.other };
    }
    auto const isLostIn = [&](NameTable const* table) {
        return table->find(name, LostNames, audience).entry != nullptr;
    };
    if (isLostIn(&frame.opened) || std::ranges::any_of(frame.openTables, isLostIn))
        return Lookup { .result = LookupResult::Lost };
    return std::nullopt;
}

/// @return All different meanings of one kind that a name has in what a module opens.
std::vector<NameEntry const*> NameLookup::openedHeads(Frame const& frame,
                                                      std::string_view name,
                                                      NameKind kind)
{
    auto heads = std::vector<NameEntry const*> {};
    auto known = std::set<std::string> {};
    auto const addFrom = [&](NameTable const& table) {
        auto const found = table.all().find(name);
        if (found == table.all().end())
            return;
        for (auto const& entry: found->second)
        {
            if (entry.kind == kind && known.insert(definitionKey(entry)).second)
                heads.push_back(&entry);
        }
    };
    addFrom(frame.opened);
    for (auto const* const table: frame.openTables)
        addFrom(*table);
    return heads;
}

Lookup NameLookup::findFirst(std::string_view name, std::span<NameKind const> kinds) const
{
    for (auto const& frame: _frames | std::views::reverse)
    {
        if (auto const found = findIn(*frame.own, name, kinds, Audience::Module))
            return *found;
        if (auto const found = findOpened(frame, name, kinds, Audience::Public))
            return *found;
    }
    if (auto const found = findIn(_builtins, name, kinds, Audience::Public))
        return *found;

    auto const isValue = std::ranges::contains(kinds, NameKind::Value);
    if (isValue && std::ranges::any_of(_frames, [&](Frame const& frame) {
            return frame.own->later().contains(name);
        }))
        return { .result = LookupResult::Later };
    if (std::ranges::any_of(_frames, &Frame::hasUnknownNames))
        return { .result = LookupResult::Lost };
    for (auto const& frame: _frames | std::views::reverse)
        if (auto const match = findOpened(frame, name, kinds, Audience::Module);
            match && match->entry != nullptr)
            return { .result = LookupResult::Private, .entry = match->entry };
    return { .result = LookupResult::Missing };
}

Lookup NameLookup::findBelow(NameEntry const& head,
                             std::span<std::string_view const> parts,
                             std::span<NameKind const> kinds) const
{
    auto const isValue = std::ranges::contains(kinds, NameKind::Value);
    // In front of the last part there can be a value with fields.
    auto const inFront = isValue ? std::span<NameKind const> { Values } : kinds.first(0);
    auto const* table = head.inside.get();
    auto container = head.kind;
    auto used = std::size_t { 1 };
    auto inType = std::optional<Lookup> {}; // the last part as a case of a type with the name of a module
    for (auto const& part: parts.subspan(1))
    {
        ++used;
        auto const audience = audienceFor(*table);
        auto const isLast = used == parts.size();
        auto const wanted = isLast ? kinds : inFront;
        auto found =
            findIn(*table, part, wanted, audience).value_or(Lookup { .result = LookupResult::Missing });
        found.used = used;
        found.module = table;
        found.container = container;
        if (found.result != LookupResult::Missing)
            return found;
        if (!isLast)
        {
            auto const inner = table->find(part, Containers, audience);
            auto const type = table->find(part, Types, audience);
            if (type.entry != nullptr && type.entry != inner.entry && type.entry->inside
                && used + 1 == parts.size())
                if (auto const unionCase = findIn(*type.entry->inside, parts.back(), kinds, Audience::Public))
                {
                    inType = unionCase;
                    inType->used = parts.size();
                    inType->module = type.entry->inside.get();
                    inType->container = NameKind::Type;
                }
            if (inner.entry != nullptr && inner.entry->inside)
            {
                table = inner.entry->inside.get();
                container = inner.entry->kind;
                continue;
            }
        }
        if (isValue && table->later().contains(part))
        {
            found.result = LookupResult::Later;
        }
        else if (auto const hidden = table->find(part, wanted, Audience::Module); hidden.entry != nullptr)
        {
            found.result = LookupResult::Private;
            found.entry = hidden.entry;
        }
        return isLast ? inType.value_or(found) : found;
    }
    return { .result = LookupResult::Missing };
}

Lookup NameLookup::find(std::span<std::string_view const> parts, std::span<NameKind const> kinds) const
{
    auto const name = parts.front();
    if (parts.size() == 1)
        return findFirst(name, kinds);
    if (std::ranges::contains(kinds, NameKind::Value))
        if (auto const value = findFirst(name, Values);
            value.result != LookupResult::Missing && value.result != LookupResult::Lost)
            return value;

    // Only a case can be meant to be in a union.
    auto const isCase = parts.size() == 2 && std::ranges::contains(kinds, NameKind::Case)
                        && syntax::isCapitalized(parts.back());
    auto failure = std::optional<Lookup> {};
    auto hasCandidate = false;
    auto const search = [&](auto const& headsOf) -> std::optional<Lookup> {
        for (auto const kind: Containers)
        {
            auto const heads = headsOf(kind);
            if (auto found = findBelowOne(heads, parts, kinds, failure))
                return found;
            hasCandidate = hasCandidate || (!heads.empty() && (kind == NameKind::Module || isCase));
        }
        return std::nullopt;
    };
    auto const headsIn = [&](NameTable const& table) {
        return [&](NameKind kind) {
            auto const* const head = table.find(name, { &kind, 1 }, Audience::Module).entry;
            return head == nullptr ? std::vector<NameEntry const*> {} : std::vector { head };
        };
    };
    for (auto const& frame: _frames | std::views::reverse)
    {
        if (auto const found = search(headsIn(*frame.own)))
            return *found;
        if (hasCandidate)
            break;
        if (auto const found = search([&](NameKind kind) { return openedHeads(frame, name, kind); }))
            return *found;
        if (hasCandidate)
            break;
    }
    if (auto const found = search(headsIn(_builtins)))
        return *found;
    return failure ? *failure : findFirst(name, Modules);
}

/// Looks for a member in candidates that are equally close.
/// @param failure Receives why there is none, unless it holds something that tells more.
/// @return The member, an error if two candidates have it, or nothing if none has it.
std::optional<Lookup> NameLookup::findBelowOne(std::span<NameEntry const* const> heads,
                                               std::span<std::string_view const> parts,
                                               std::span<NameKind const> kinds,
                                               std::optional<Lookup>& failure) const
{
    auto result = std::optional<Lookup> {};
    auto const* resultHead = static_cast<NameEntry const*>(nullptr);
    for (auto const* const head: heads)
    {
        auto const found = findBelow(*head, parts, kinds);
        if (found.result == LookupResult::Lost)
            return found;
        auto const hasMember = found.result != LookupResult::Missing && found.result != LookupResult::Later
                               && found.result != LookupResult::Private;
        if (hasMember && result)
            return Lookup { .result = LookupResult::Ambiguous, .entry = resultHead, .other = head };
        if (hasMember)
        {
            result = found;
            resultHead = head;
        }
        else if (!failure
                 || (failure->result == LookupResult::Missing && found.result != LookupResult::Missing))
        {
            failure = found;
        }
    }
    return result;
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
        if (table.find(name, kinds, audience).entry != nullptr)
            closest.consider(name);
}

} // namespace endo::frontend
