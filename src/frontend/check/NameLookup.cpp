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
    _frames.push_back({ .own = &module, .opened = NameTable {}, .openModules = {} });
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
    if (frame.openModules.insert(&module).second)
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

Lookup NameLookup::findFirst(std::string_view name, std::span<NameKind const> kinds) const
{
    for (auto const& frame: _frames | std::views::reverse)
    {
        if (auto const found = findIn(*frame.own, name, kinds, Audience::Module))
            return *found;
        if (auto const found = findIn(frame.opened, name, kinds, Audience::Public))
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
        if (auto const match = frame.opened.find(name, kinds, Audience::Module); match.entry != nullptr)
            return { .result = LookupResult::Private, .entry = match.entry };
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
            constexpr auto Containers = std::array { NameKind::Module, NameKind::Type };
            auto const inner = table->find(part, Containers, audience);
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
    auto heads = std::vector<NameEntry const*> { findFirst(name, Modules).entry,
                                                 _builtins.find(name, Modules, Audience::Public).entry,
                                                 findFirst(name, Types).entry };
    std::erase_if(heads, [](NameEntry const* head) { return head == nullptr || !head->inside; });
    if (heads.empty())
        return findFirst(name, Modules);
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
