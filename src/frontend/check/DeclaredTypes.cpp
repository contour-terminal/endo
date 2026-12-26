// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <format>
#include <iterator>
#include <ranges>
#include <utility>

#include <frontend/check/DeclaredTypes.hpp>
#include <frontend/check/Modules.hpp>
#include <frontend/check/Target.hpp>
#include <frontend/syntax/Table.hpp>

namespace endo::frontend
{

DeclaredField const* DeclaredRecord::find(std::string_view field) const
{
    return syntax::findRow(fields, field, &DeclaredField::name);
}

DeclaredCase const* DeclaredUnion::find(std::string_view caseName) const
{
    return syntax::findRow(cases, caseName, &DeclaredCase::name);
}

void DeclaredTypes::addName(TypeName const& name, TypeParameters parameters)
{
    _parameters.insert_or_assign(name, std::move(parameters));
}

TypeParameters const* DeclaredTypes::parametersOf(TypeName const& name) const
{
    auto const known = _parameters.find(name);
    return known == _parameters.end() ? nullptr : &known->second;
}

void DeclaredTypes::add(DeclaredRecord record)
{
    auto const name = record.name;
    auto [contents, isNew] = _contents.try_emplace(name);
    if (!isNew)
        return;
    auto const& added = _records.emplace(name, std::move(record)).first->second;
    for (auto const& field: added.fields)
    {
        contents->second.push_back(field.type);
        if (auto& owners = _byField[field.name]; owners.empty() || owners.back() != &added)
            owners.push_back(&added);
    }
}

void DeclaredTypes::add(DeclaredUnion type)
{
    auto const name = type.name;
    auto [contents, isNew] = _contents.try_emplace(name);
    if (!isNew)
        return;
    for (auto const& each: type.cases)
        for (auto const& part: each.parts)
            contents->second.push_back(part.type);
    _unions.emplace(name, std::move(type));
}

void DeclaredTypes::add(DeclaredAlias type)
{
    auto const name = type.name;
    if (_contents.try_emplace(name, std::vector { type.base }).second)
        _aliases.emplace(name, std::move(type));
}

DeclaredUnion const* DeclaredTypes::findUnion(TypeName const& name) const
{
    auto const known = _unions.find(name);
    return known == _unions.end() ? nullptr : &known->second;
}

DeclaredAlias const* DeclaredTypes::findAlias(TypeName const& name) const
{
    auto const known = _aliases.find(name);
    return known == _aliases.end() ? nullptr : &known->second;
}

DeclaredRecord const* DeclaredTypes::findRecord(TypeName const& name) const
{
    auto const known = _records.find(name);
    return known == _records.end() ? nullptr : &known->second;
}

/// @return Whether it is a type of an earlier command, or of a module that one has imported, that is not in
/// scope any more. A value can still have it.
bool DeclaredTypes::isHidden(TypeName const& name) const
{
    return _shown != nullptr && !name.module.empty() && name.module != BuiltinModule
           && !_shown->contains(name);
}

std::string DeclaredTypes::textOf(TypeName const& name) const
{
    if (_shown == nullptr)
        return toString(name);
    // What tells two modules of one name apart is nothing that anybody can write.
    auto const written = [](TypeName const& type) {
        auto text = toString(type);
        return text.substr(std::min(text.find_first_not_of("./"), text.size()));
    };
    auto text = written(name);
    auto const isShared = std::ranges::any_of(_parameters | std::views::keys, [&](TypeName const& other) {
        return other != name && written(other) == text;
    });
    if (auto const file = _files.find(name.module); isShared && file != _files.end() && !file->second.empty())
        return std::format("{} of '{}'", text, file->second);
    return isHidden(name) && std::ranges::contains(*_shown, text, written) ? text + " (defined earlier)"
                                                                           : text;
}

std::vector<DeclaredRecord const*> DeclaredTypes::findRecords(std::span<std::string_view const> fields,
                                                              FieldMatch match,
                                                              TypeOrigin origin) const
{
    // The rarest field leaves the fewest records to look at.
    auto const* fewest = static_cast<std::vector<DeclaredRecord const*> const*>(nullptr);
    for (auto const field: fields)
    {
        auto const owners = _byField.find(field);
        if (owners == _byField.end())
            return {};
        if (fewest == nullptr || owners->second.size() < fewest->size())
            fewest = &owners->second;
    }
    auto found = std::vector<DeclaredRecord const*> {};
    if (fewest == nullptr)
        return found;
    std::ranges::copy_if(*fewest, std::back_inserter(found), [&](DeclaredRecord const* record) {
        return record->origin == origin && !isHidden(record->name)
               && (match == FieldMatch::Some || record->fields.size() == fields.size())
               && std::ranges::all_of(fields,
                                      [&](auto const field) { return record->find(field) != nullptr; });
    });
    return found;
}

void DeclaredTypes::findLimits(Unifier& unifier)
{
    for (auto const limit: { TypeLimit::Comparable, TypeLimit::FunctionFree })
        findLimit(unifier, limit);
    findOrdered(unifier);
}

/// A type with a condition is ordered as its base type is. That can be another such type, and none is its own
/// base. So it starts with those that are made of another type, and goes from there to the ones made of them.
void DeclaredTypes::findOrdered(Unifier& unifier)
{
    auto users = std::map<TypeName, std::vector<TypeName>> {};
    auto todo = std::vector<TypeName> {};
    for (auto const& [name, alias]: _aliases)
    {
        auto const base = unifier.part(alias.base.type, 1);
        auto const isOpen = unifier.kind(base) == TermKind::Variable || unifier.kind(base) == TermKind::Rigid;
        if (unifier.kind(base) == TermKind::Named && findAlias(unifier.nameOf(base)) != nullptr)
            users[unifier.nameOf(base)].push_back(name);
        else if (!isOpen && unifier.meetsItself(base, TypeLimit::Ordered))
            todo.push_back(name);
    }
    while (!todo.empty())
    {
        auto const name = std::move(todo.back());
        todo.pop_back();
        _ordered.insert(name);
        if (auto const known = users.find(name); known != users.end())
            todo.insert(todo.end(), known->second.begin(), known->second.end());
    }
}

/// A type breaks a limit if a part of it does, also through other types. It starts with those that do so
/// themselves, and goes from there to the types that use them.
void DeclaredTypes::findLimit(Unifier& unifier, TypeLimit limit)
{
    auto users = std::map<TypeName, std::vector<TypeName>> {};
    auto todo = std::vector<TypeName> {};
    for (auto const& [name, contents]: _contents)
        for (auto const& content: contents)
            for (auto const part: unifier.partsFirst(unifier.part(content.type, 1)))
            {
                if (unifier.kind(part) == TermKind::Named)
                    users[unifier.nameOf(part)].push_back(name);
                if (!unifier.meetsItself(part, limit))
                    todo.push_back(name);
            }
    while (!todo.empty())
    {
        auto const name = std::move(todo.back());
        todo.pop_back();
        auto& notMet = _notMet[name];
        if (notMet.contains(limit))
            continue;
        notMet = notMet | LimitSet { limit };
        if (auto const known = users.find(name); known != users.end())
            todo.insert(todo.end(), known->second.begin(), known->second.end());
    }
}

std::set<TypeName> DeclaredTypes::findGrowing(Unifier& unifier) const
{
    auto const isOpen = [&](TermId type) {
        return unifier.kind(type) == TermKind::Variable || unifier.kind(type) == TermKind::Rigid;
    };
    auto const grows = [&](TermId argument) {
        return !isOpen(argument) && std::ranges::any_of(unifier.partsFirst(argument), isOpen);
    };
    auto uses = std::map<TypeName, std::set<TypeName>> {};
    auto growing = std::vector<std::pair<TypeName, TypeName>> {};
    for (auto const& [name, contents]: _contents)
        for (auto const& content: contents)
            for (auto const part: unifier.partsFirst(unifier.part(content.type, 1)))
            {
                if (unifier.kind(part) != TermKind::Named)
                    continue;
                uses[name].insert(unifier.nameOf(part));
                if (std::ranges::any_of(unifier.parts(part), grows))
                    growing.emplace_back(name, unifier.nameOf(part));
            }
    // It has no end only if the way leads back to the type.
    auto const reaches = [&](TypeName const& from, TypeName const& to) {
        auto seen = std::set<TypeName> {};
        auto todo = std::vector { from };
        while (!todo.empty())
        {
            auto const name = std::move(todo.back());
            todo.pop_back();
            if (name == to)
                return true;
            if (!seen.insert(name).second)
                continue;
            if (auto const known = uses.find(name); known != uses.end())
                todo.insert(todo.end(), known->second.begin(), known->second.end());
        }
        return false;
    };
    auto found = std::set<TypeName> {};
    for (auto const& [name, part]: growing)
        if (reaches(part, name))
            found.insert(name);
    return found;
}

bool DeclaredTypes::meets(TypeName const& type, TypeLimit limit) const
{
    if (limit == TypeLimit::Ordered)
        return _ordered.contains(type);
    auto const known = _notMet.find(type);
    return known == _notMet.end() || !known->second.contains(limit);
}

} // namespace endo::frontend
