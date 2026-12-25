// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstddef>
#include <ranges>
#include <set>
#include <utility>
#include <vector>

#include <frontend/check/TypeAliases.hpp>

namespace endo::frontend
{

namespace
{
    /// The most parts of a type that are looked at. A type with more of them is too large, see
    /// Unifier::isTooLarge().
    constexpr auto MaxParts = std::size_t { 10'000 };
} // namespace

DeclaredAlias const* TypeAliases::aliasOf(TermId type) const
{
    return _unifier.kind(type) == TermKind::Named ? _declared.findAlias(_unifier.nameOf(type)) : nullptr;
}

bool TypeAliases::isIn(TermId type) const
{
    if (!_declared.hasAliases())
        return false;
    return std::ranges::any_of(_unifier.partsFirst(type),
                               [&](TermId part) { return aliasOf(part) != nullptr; });
}

std::optional<TypeName> TypeAliases::nameIfAlias(TermId type) const
{
    auto const resolved = _unifier.resolve(type);
    if (aliasOf(resolved) == nullptr || !_unifier.parts(resolved).empty())
        return std::nullopt;
    return _unifier.nameOf(resolved);
}

TermId TypeAliases::baseOf(TermId type, DeclaredAlias const& alias) const
{
    // The type itself comes first in the type of this function, so its arguments are the variables in order.
    auto const arguments = _unifier.parts(type) | std::ranges::to<std::vector>();
    return _unifier.part(_unifier.apply(alias.base, arguments), 1);
}

TermId TypeAliases::plain(TermId type) const
{
    if (aliasOf(type) == nullptr)
        return _unifier.resolve(type);
    // All on the way have the same base type, so a long chain is followed once, and not once for each of
    // them.
    auto names = std::vector<TypeName> {};
    while (auto const* const alias = aliasOf(type))
    {
        if (_unifier.parts(type).empty())
        {
            if (auto const known = _plain.find(_unifier.nameOf(type)); known != _plain.end())
            {
                type = known->second;
                break;
            }
            names.push_back(_unifier.nameOf(type));
        }
        type = baseOf(type, *alias);
    }
    type = _unifier.resolve(type);
    for (auto& name: names)
        _plain.emplace(std::move(name), type);
    return type;
}

bool TypeAliases::isReadOnly(TermId type) const
{
    // What can be compared contains no function and no 'ref'.
    return _unifier.kind(type) != TermKind::Named || _unifier.meetsItself(type, TypeLimit::Comparable);
}

TermId TypeAliases::withParts(TermId type, Replacement const& replacement) const
{
    auto const extent = replacement.extent;
    auto const kind = _unifier.kind(type);
    auto const old = _unifier.parts(type) | std::ranges::to<std::vector>();
    auto const isFixed = extent == Extent::Usable && (kind == TermKind::Ref || !isReadOnly(type));
    if (old.empty() || isFixed)
        return type;
    auto parts = std::vector<TermId> {};
    for (auto const part: old)
        parts.push_back(replacement.types.at(_unifier.resolve(part)));
    if (extent == Extent::Usable && kind == TermKind::Function)
        parts.front() = old.front();
    if (std::ranges::equal(parts, old, {}, {}, [&](TermId part) { return _unifier.resolve(part); }))
        return type;
    if (kind == TermKind::Function)
        return _unifier.function(parts[0], parts[1], _unifier.passingOf(type));
    return kind == TermKind::Named ? _unifier.named(TypeName { _unifier.nameOf(type) }, std::move(parts))
                                   : _unifier.make(kind, std::move(parts));
}

TermId TypeAliases::tooLarge() const
{
    constexpr auto Doublings = 20;
    auto type = _unifier.primitive(typedtree::Primitive::Unit);
    for ([[maybe_unused]] auto const index: std::views::iota(0, Doublings))
        type = _unifier.make(TermKind::Tuple, { type, type });
    return type;
}

TermId TypeAliases::erased(TermId type)
{
    auto const result = without(type, _erased);
    if (!_erased.otherwise && _unifier.isTooLarge(result))
        _erased.otherwise = _unifier.any();
    return result;
}

/// A type becomes another one when all its parts have done so.
TermId TypeAliases::without(TermId type, Replacement& replacement) const
{
    if (!_declared.hasAliases())
        return type;
    auto& [extent, types, bases, otherwise] = replacement;
    auto const resolved = _unifier.resolve(type);
    auto todo = std::vector { resolved };
    auto newBases = std::size_t { 0 };
    while (!todo.empty())
    {
        auto const current = todo.back();
        if (types.contains(current))
        {
            todo.pop_back();
            continue;
        }
        auto const before = todo.size();
        if (aliasOf(current) == nullptr)
        {
            for (auto const part: _unifier.parts(current))
                if (auto const id = _unifier.resolve(part); !types.contains(id))
                    todo.push_back(id);
            if (todo.size() == before)
                types.emplace(current, withParts(current, replacement));
            continue;
        }
        if (otherwise)
        {
            types.emplace(current, *otherwise);
            continue;
        }
        // Each base type is at least one part of the result.
        if (newBases == MaxParts)
        {
            types.emplace(resolved, tooLarge());
            return types.at(resolved);
        }
        auto const [base, isNew] = bases.try_emplace(current);
        if (isNew)
        {
            base->second = plain(current);
            ++newBases;
        }
        if (auto const known = types.find(base->second); known != types.end())
            types.emplace(current, known->second);
        else
            todo.push_back(base->second);
    }
    return types.at(resolved);
}

std::expected<void, UnifyError> TypeAliases::fit(TermId expected, TermId actual)
{
    auto const isSame = _unifier.unify(expected, actual);
    if (!isSame && (isIn(expected) || isIn(actual)) && fitParts(expected, actual))
        return {};
    return isSame;
}

bool TypeAliases::tryFit(TermId expected, TermId actual)
{
    if (_unifier.unify(expected, actual))
        return true;
    if (!isIn(expected) && !isIn(actual))
        return false;
    // A copy with other unknown parts shows whether it is possible.
    auto const both = _unifier.make(TermKind::Tuple, { expected, actual });
    auto variables = _unifier.partsFirst(both);
    std::erase_if(variables, [&](TermId part) { return _unifier.kind(part) != TermKind::Variable; });
    auto const copy =
        _unifier.instantiate({ .type = both, .variables = std::move(variables) }, Unifier::GenericLevel - 1)
            .type;
    return fitParts(_unifier.part(copy, 0), _unifier.part(copy, 1)) && fitParts(expected, actual);
}

bool TypeAliases::fitParts(TermId expected, TermId actual) const
{
    constexpr auto Containers = std::to_array<TermKind>({ TermKind::List,
                                                          TermKind::Option,
                                                          TermKind::Result,
                                                          TermKind::Tuple,
                                                          TermKind::Lazy,
                                                          TermKind::Seq,
                                                          TermKind::Named });
    auto todo = std::vector { std::pair { expected, actual } };
    auto done = std::set<std::pair<TermId, TermId>> {};
    auto pairsOfParts = std::size_t { 0 };
    while (!todo.empty())
    {
        if (pairsOfParts > MaxParts)
            return false;
        auto const [wanted, given] =
            std::pair { _unifier.resolve(todo.back().first), _unifier.resolve(todo.back().second) };
        todo.pop_back();
        if (!done.emplace(wanted, given).second || _unifier.unify(wanted, given))
            continue;
        auto const kind = _unifier.kind(given);
        auto const isSameKind =
            _unifier.kind(wanted) == kind && _unifier.parts(wanted).size() == _unifier.parts(given).size()
            && (kind != TermKind::Named || _unifier.nameOf(wanted) == _unifier.nameOf(given));
        if (isSameKind && kind == TermKind::Function)
        {
            if (_unifier.passingOf(wanted) != _unifier.passingOf(given))
                return false;
            // A function that takes more than what is needed can be used.
            todo.emplace_back(_unifier.part(given, 0), _unifier.part(wanted, 0));
            todo.emplace_back(_unifier.part(wanted, 1), _unifier.part(given, 1));
            pairsOfParts += 2;
        }
        else if (isSameKind && std::ranges::contains(Containers, kind) && isReadOnly(given))
        {
            for (auto const& [wantedPart, givenPart]:
                 std::views::zip(_unifier.parts(wanted), _unifier.parts(given)))
                todo.emplace_back(wantedPart, givenPart);
            pairsOfParts += _unifier.parts(given).size();
        }
        else if (auto const* const alias = isSameKind ? nullptr : aliasOf(given))
        {
            todo.emplace_back(wanted, baseOf(given, *alias));
        }
        else
        {
            return false;
        }
    }
    return true;
}

std::optional<TermId> TypeAliases::join(TermId left, TermId right)
{
    if (fit(left, right))
        return left;
    if (!isIn(left) && !isIn(right))
        return std::nullopt;
    if (fit(right, left))
        return right;
    auto replacement = Replacement { .extent = Extent::Usable, .types = {}, .bases = {}, .otherwise = {} };
    auto const wider = without(left, replacement);
    return fit(wider, right) ? std::optional { wider } : std::nullopt;
}

} // namespace endo::frontend
