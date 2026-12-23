// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <vector>

#include <frontend/check/NameLookup.hpp>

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

    /// @return How much an unsuccessful search tells; the message is about the one that tells most.
    [[nodiscard]] int weightOf(LookupResult result)
    {
        constexpr auto Order = std::array {
            LookupResult::Missing, LookupResult::Later,     LookupResult::Private,
            LookupResult::Lost,    LookupResult::Ambiguous, LookupResult::Found,
        };
        auto const results = std::span { Order };
        return static_cast<int>(std::ranges::find(results, result) - results.begin());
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
    auto const isSame = [](NameEntry const& left, NameEntry const& right) {
        return left.target == right.target && left.setter == right.setter && left.inside == right.inside;
    };
    for (auto const& kind: kinds)
    {
        auto match = frame.opened.find(name, { &kind, 1 }, audience);
        for (auto const* const table: frame.openTables)
        {
            auto const more = table->find(name, { &kind, 1 }, audience);
            for (auto const* const entry: { more.entry, more.other })
                if (entry != nullptr && match.entry == nullptr)
                    match.entry = entry;
                else if (entry != nullptr && match.other == nullptr && !isSame(*match.entry, *entry))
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

bool NameLookup::isOwnName(std::string_view name) const
{
    return std::ranges::any_of(_frames, [&](Frame const& frame) {
        return frame.own->find(name, Containers, Audience::Module).entry != nullptr;
    });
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
        if (isLast && inType)
            return *inType;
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
        return found;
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

    // A built-in module adds to one of the same name, and a type can have the name of a module.
    auto const module = findFirst(name, Modules);
    auto const type = findFirst(name, Types);
    auto const isAmbiguous = [](Lookup const& head) {
        return head.result == LookupResult::Ambiguous;
    };
    if (!isOwnName(name) && (isAmbiguous(module) || isAmbiguous(type)))
        return isAmbiguous(module) ? module : type;
    auto heads = std::vector<NameEntry const*> {
        isAmbiguous(module) ? nullptr : module.entry,
        _builtins.find(name, Modules, Audience::Public).entry,
        isAmbiguous(type) ? nullptr : type.entry,
    };
    std::erase_if(heads, [](NameEntry const* head) { return head == nullptr || !head->inside; });
    if (heads.empty())
        return module;
    auto best = findBelow(*heads.front(), parts, kinds);
    for (auto const* const head: heads | std::views::drop(1))
        if (auto const found = findBelow(*head, parts, kinds); weightOf(found.result) > weightOf(best.result))
            best = found;
    return best;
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
