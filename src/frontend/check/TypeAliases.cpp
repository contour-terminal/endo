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

TermId TypeAliases::baseOf(TermId type, DeclaredAlias const& alias) const
{
    // The type itself comes first in the type of this function, so its arguments are the variables in order.
    auto const arguments = _unifier.parts(type) | std::ranges::to<std::vector>();
    return _unifier.part(_unifier.apply(alias.base, arguments), 1);
}

TermId TypeAliases::plain(TermId type) const
{
    while (auto const* const alias = aliasOf(type))
        type = baseOf(type, *alias);
    return _unifier.resolve(type);
}

bool TypeAliases::isReadOnly(TermId type) const
{
    // What can be compared contains no function and no 'ref'.
    return _unifier.kind(type) != TermKind::Named || _unifier.meetsItself(type, TypeLimit::Comparable);
}

TermId TypeAliases::withParts(TermId type, Extent extent, Replaced const& replaced) const
{
    auto const kind = _unifier.kind(type);
    auto const old = _unifier.parts(type) | std::ranges::to<std::vector>();
    auto const isFixed = extent == Extent::Usable && (kind == TermKind::Ref || !isReadOnly(type));
    if (old.empty() || isFixed)
        return type;
    auto parts = std::vector<TermId> {};
    for (auto const part: old)
        parts.push_back(replaced.at(_unifier.resolve(part)));
    if (extent == Extent::Usable && kind == TermKind::Function)
        parts.front() = old.front();
    if (std::ranges::equal(parts, old, {}, {}, [&](TermId part) { return _unifier.resolve(part); }))
        return type;
    return kind == TermKind::Named ? _unifier.named(TypeName { _unifier.nameOf(type) }, std::move(parts))
                                   : _unifier.make(kind, std::move(parts));
}

/// The parts of a type come before it. Only the base of a type with a condition is a new type to look into.
/// The nesting of these calls is that of the declarations.
TermId TypeAliases::without(TermId type, Extent extent, Replaced& replaced) const
{
    if (!_declared.hasAliases())
        return type;
    for (auto const part: _unifier.partsFirst(type))
    {
        if (replaced.contains(part))
            continue;
        auto const* const alias = aliasOf(part);
        replaced.emplace(part,
                         alias == nullptr ? withParts(part, extent, replaced)
                                          : without(baseOf(part, *alias), extent, replaced));
    }
    return replaced.at(_unifier.resolve(type));
}

std::expected<void, UnifyError> TypeAliases::fit(TermId expected, TermId actual)
{
    auto const isSame = _unifier.unify(expected, actual);
    if (!isSame && (isIn(expected) || isIn(actual)) && fitParts(expected, actual))
        return {};
    return isSame;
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
    while (!todo.empty())
    {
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
            // A function that takes more than what is needed can be used.
            todo.emplace_back(_unifier.part(given, 0), _unifier.part(wanted, 0));
            todo.emplace_back(_unifier.part(wanted, 1), _unifier.part(given, 1));
        }
        else if (isSameKind && std::ranges::contains(Containers, kind) && isReadOnly(given))
        {
            for (auto const& [wantedPart, givenPart]:
                 std::views::zip(_unifier.parts(wanted), _unifier.parts(given)))
                todo.emplace_back(wantedPart, givenPart);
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
    auto replaced = Replaced {};
    auto const wider = without(left, Extent::Usable, replaced);
    return fit(wider, right) ? std::optional { wider } : std::nullopt;
}

} // namespace endo::frontend
