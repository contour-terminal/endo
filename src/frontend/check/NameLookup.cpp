// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <deque>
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

    /// @param function The function `tryPort` of a type.
    /// @return Whether it is that of this type.
    [[nodiscard]] bool isOfType(NameEntry const& function, NameEntry const& type)
    {
        return type.target == Target { std::get<TryRef>(*function.target).type };
    }

    /// Looks for the meanings of the first part of a name.
    /// @param tables The tables of one place.
    /// @param place Where that part stands in the whole name.
    [[nodiscard]] std::vector<NameEntry const*> meaningsIn(std::span<NameTable const* const> tables,
                                                           std::span<std::string_view const> parts,
                                                           std::span<NameKind const> kinds,
                                                           Audience audience,
                                                           PartPlace place)
    {
        auto entries = std::vector<NameEntry const*> {};
        for (auto const* const table: tables)
        {
            auto const found = table->all().find(parts.front());
            if (found == table->all().end())
                continue;
            // A value that is still to come takes the place of the function of a type.
            auto const isReplaced = table->later().contains(parts.front());
            for (auto const& entry: found->second)
                if (std::ranges::contains(kinds, entry.kind) && isVisible(entry, audience)
                    && isDefinedFor(entry, parts) && (place == PartPlace::Behind || !entry.isByPath)
                    && !(isReplaced && isTryFunction(entry)))
                    entries.push_back(&entry);
        }
        return entries;
    }

    /// Finds the inline module and the file that one name with dots stands for.
    /// @param entries At least one module.
    [[nodiscard]] Lookup selectedModules(std::span<NameEntry const* const> entries)
    {
        auto const inner = std::ranges::find(entries, false, &NameEntry::isByPath);
        auto const file = std::ranges::find(entries, true, &NameEntry::isByPath);
        if (inner == entries.end() || file == entries.end())
            return { .result = LookupResult::Found, .entry = entries.front() };
        return { .result = LookupResult::Found, .entry = *inner, .other = *file };
    }

    /// @return What two modules that one name stands for have together.
    [[nodiscard]] Lookup combined(Lookup const& left, Lookup const& right)
    {
        if (right.result != LookupResult::Found)
            return left;
        if (left.result != LookupResult::Found)
            return right;
        if (isSameDefinition(*left.entry, *right.entry))
            return left;
        auto both = left;
        both.result = LookupResult::Ambiguous;
        both.other = right.entry;
        return both;
    }
} // namespace

NameLookup::NameLookup(NameTable const& builtins,
                       NameTable& file,
                       std::deque<NameCounts> const& laterLocals,
                       NameTable const* earlier):
    _builtins { builtins }, _earlier { earlier }, _laterLocals { laterLocals }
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

NameTable NameLookup::openedNames() const
{
    auto const& frame = _frames.back();
    auto names = frame.opened;
    for (auto const* const table: frame.openTables)
        names.addAll(*table);
    if (frame.hasUnknownNames)
        names.setUnknown();
    return names;
}

Audience NameLookup::audienceFor(NameTable const& table) const
{
    return std::ranges::contains(_frames, &table, &Frame::own) ? Audience::Module : Audience::Public;
}

NameLookup::Place NameLookup::openedPlace(Audience audience) const
{
    auto place = Place { .tables = {}, .audience = audience, .kind = PlaceKind::Opened };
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
        places.push_back({ .tables = { frame.own }, .audience = Audience::Module, .kind = PlaceKind::Own });
    places.push_back(openedPlace(Audience::Public));
    if (_earlier != nullptr)
        places.push_back(
            { .tables = { _earlier }, .audience = Audience::Public, .kind = PlaceKind::Earlier });
    places.push_back({ .tables = { &_builtins }, .audience = Audience::Public, .kind = PlaceKind::Builtin });
    return places;
}

/// @return Whether a value of that name is defined further down, in the file or in a block around the place.
bool NameLookup::isDefinedLater(std::string_view name) const
{
    auto const isIn = [&](NameCounts const& later) {
        return later.contains(name);
    };
    return std::ranges::any_of(_laterLocals, isIn)
           || std::ranges::any_of(
               _frames, isIn, [](Frame const& frame) -> NameCounts const& { return frame.own->later(); });
}

/// @param function The function `tryPort` of a type.
/// @return What `Port` finds.
Lookup NameLookup::findTypeOf(NameEntry const& function) const
{
    auto const& type = std::get<TryRef>(*function.target).type;
    auto const name = std::string_view { type.name }.substr(type.name.rfind('.') + 1);
    return findFirst(std::array { name }, Types);
}

/// @return Why there is no meaning of a name that no place defines.
Lookup NameLookup::explainMissing(std::string_view name, std::span<NameKind const> kinds) const
{
    auto const isValue = std::ranges::contains(kinds, NameKind::Value);
    if (isValue && isDefinedLater(name))
        return { .result = LookupResult::Later };
    if (std::ranges::any_of(_frames, &Frame::hasUnknownNames))
        return { .result = LookupResult::Lost };
    auto hidden = meaningsIn(
        openedPlace(Audience::Module).tables, std::array { name }, kinds, Audience::Module, PartPlace::First);
    std::erase_if(hidden, [](NameEntry const* entry) { return isVisible(*entry, Audience::Public); });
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
        auto entries = meaningsIn(place.tables, parts, wanted, place.audience, PartPlace::First);
        std::erase_if(entries, [&](NameEntry const* entry) {
            if (entry->kind == NameKind::Type)
                return isValue && !isDotted && !isCallable(entry->form);
            if (!isTryFunction(*entry))
                return false;
            auto const type = findTypeOf(*entry);
            return type.result == LookupResult::Found && !isOfType(*entry, *type.entry);
        });
        auto const isLost = [&](NameTable const* table) {
            return isLostIn(*table, name) || (place.kind == PlaceKind::Own && table->isUnknown());
        };
        auto const isAnyLost = entries.empty() && std::ranges::any_of(place.tables, isLost);
        if (entries.empty() && !isAnyLost)
            continue;
        auto const isOutside = place.kind == PlaceKind::Opened || place.kind == PlaceKind::Earlier;
        if (isOutside && isValue && isDefinedLater(name))
            return { .result = LookupResult::Later };
        if (isAnyLost)
            return { .result = LookupResult::Lost };
        auto const found =
            isDotted ? findMember(entries, place.audience, parts, kinds) : selected(entries, kinds);
        // Behind a module, as in `Net.tryPort`, it is clear whose function it is.
        if (found.result != LookupResult::Found || found.module != nullptr || !isTryFunction(*found.entry))
            return found;
        auto const type = findTypeOf(*found.entry);
        if (type.result != LookupResult::Ambiguous)
            return found;
        return { .result = LookupResult::Ambiguous,
                 .entry = found.entry,
                 .other = isOfType(*found.entry, *type.entry) ? type.other : type.entry };
    }
    return explainMissing(name, isDotted ? wanted : kinds);
}

/// Looks for the other parts of a name in what its first part stands for.
/// @param heads What the first part stands for in one place; at least one.
Lookup NameLookup::findMember(std::span<NameEntry const* const> heads,
                              Audience audience,
                              std::span<std::string_view const> parts,
                              std::span<NameKind const> kinds) const
{
    auto const head = selected(heads, Heads);
    if (head.result == LookupResult::Found && head.entry->kind == NameKind::Value)
        return head;
    // What is private in an opened module does not count.
    auto const isLacking = [&](Lookup const& found) {
        return found.result == LookupResult::Missing
               || (found.result == LookupResult::Private && audience == Audience::Public);
    };
    auto result = std::optional<Lookup> {};
    for (auto const kind: Heads)
        for (auto const* const entry: heads)
            if (entry->kind == kind && (!result || isLacking(*result)))
            {
                auto const found = kind == NameKind::Value ? Lookup { .result = LookupResult::Found }
                                                           : findBelow(*entry, parts, kinds, 1);
                if (!result || found.result != LookupResult::Missing)
                    result = found;
            }
    if (result->result == LookupResult::Lost)
        return *result;
    if (isLacking(*result))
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
    auto const entriesOf =
        [&](std::span<std::string_view const> name, std::span<NameKind const> which, Audience whose) {
            return meaningsIn(tables, name, which, whose, PartPlace::Behind);
        };
    if (auto const entries = entriesOf(rest.first(1), wanted, audience); !entries.empty())
        return at(std::ranges::equal(wanted, Modules) ? selectedModules(entries) : selected(entries, wanted));
    if (table.isUnknown() || isLostIn(table, rest.front()))
        return at({ .result = LookupResult::Lost });

    auto failure = std::optional<Lookup> {};
    if (rest.size() > 1)
        for (auto const& kind: Containers)
        {
            auto best = std::optional<Lookup> {};
            auto inners = entriesOf(rest, { &kind, 1 }, audience);
            // The order of the imports does not matter.
            std::ranges::stable_partition(inners, [](NameEntry const* entry) { return !entry->isByPath; });
            for (auto const* const inner: inners)
            {
                auto const found = findBelow(*inner, parts, kinds, used + 1);
                if (found.result != LookupResult::Missing)
                    best = best ? combined(*best, found) : found;
                else if (!failure)
                    failure = found;
            }
            if (best)
                return *best;
        }
    if (failure)
        return *failure;
    if (isValue && table.later().contains(rest.front()))
        return at({ .result = LookupResult::Later });
    if (auto const hidden = entriesOf(rest.first(1), wanted, Audience::Module); !hidden.empty())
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
    if (value.result == LookupResult::Later)
        return value;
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
        considerNames(closest, *frame.own, kinds, Audience::Module, PartPlace::First);
        considerNames(closest, frame.opened, kinds, Audience::Public, PartPlace::First);
        for (auto const* const table: frame.openTables)
            considerNames(closest, *table, kinds, Audience::Public, PartPlace::First);
    }
    if (_earlier != nullptr)
        considerNames(closest, *_earlier, kinds, Audience::Public, PartPlace::First);
    considerNames(closest, _builtins, kinds, Audience::Public, PartPlace::First);
}

void considerNames(ClosestName& closest,
                   NameTable const& table,
                   std::span<NameKind const> kinds,
                   Audience audience,
                   PartPlace place)
{
    for (auto const& name: table.all() | std::views::keys)
        if (!meaningsIn(
                 std::array { &table }, std::array { std::string_view { name } }, kinds, audience, place)
                 .empty())
            closest.consider(name);
}

} // namespace endo::frontend
