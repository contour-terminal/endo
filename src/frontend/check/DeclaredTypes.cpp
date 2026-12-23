// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <iterator>
#include <utility>

#include <frontend/check/DeclaredTypes.hpp>
#include <frontend/syntax/Table.hpp>

namespace endo::frontend
{

DeclaredField const* DeclaredRecord::find(std::string_view field) const
{
    return syntax::findRow(fields, field, &DeclaredField::name);
}

void DeclaredTypes::addName(TypeName const& name, std::size_t parameters)
{
    _parameters.emplace(name, parameters);
}

std::optional<std::size_t> DeclaredTypes::parametersOf(TypeName const& name) const
{
    auto const known = _parameters.find(name);
    return known == _parameters.end() ? std::nullopt : std::optional { known->second };
}

void DeclaredTypes::add(DeclaredRecord record)
{
    auto const name = record.name;
    auto const [entry, isNew] = _records.emplace(name, std::move(record));
    if (!isNew)
        return;
    for (auto const& field: entry->second.fields)
        if (auto& owners = _byField[field.name]; owners.empty() || owners.back() != &entry->second)
            owners.push_back(&entry->second);
}

DeclaredRecord const* DeclaredTypes::findRecord(TypeName const& name) const
{
    auto const known = _records.find(name);
    return known == _records.end() ? nullptr : &known->second;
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
        return record->origin == origin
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
}

/// A type breaks a limit if a part of it does, also through other types. It starts with those that do so
/// themselves, and goes from there to the types that use them.
void DeclaredTypes::findLimit(Unifier& unifier, TypeLimit limit)
{
    auto users = std::map<TypeName, std::vector<TypeName>> {};
    auto todo = std::vector<TypeName> {};
    for (auto const& [name, record]: _records)
        for (auto const& field: record.fields)
            for (auto const part: unifier.partsFirst(unifier.part(field.type.type, 1)))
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

bool DeclaredTypes::meets(TypeName const& type, TypeLimit limit) const
{
    if (limit == TypeLimit::Ordered)
        return false;
    auto const known = _notMet.find(type);
    return known == _notMet.end() || !known->second.contains(limit);
}

} // namespace endo::frontend
