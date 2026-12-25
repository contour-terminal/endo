// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <ranges>
#include <utility>

#include <frontend/check/LendingPaths.hpp>

namespace endo::frontend
{

bool LentPlace::overlaps(LentPlace const& other) const
{
    return contains(other) || other.contains(*this);
}

bool LentPlace::contains(LentPlace const& other) const
{
    return name == other.name && parts.size() <= other.parts.size()
           && std::ranges::equal(parts, other.parts | std::views::take(parts.size()));
}

LendingPaths::Conflict LendingPaths::findGone(LentPlace const& place) const
{
    auto const found =
        std::ranges::find_if(_gone, [&](auto const& each) { return each.first.overlaps(place); });
    if (found == _gone.end())
        return std::nullopt;
    return LendingConflict { .kind = LendingConflict::Kind::Gone,
                             .place = found->first,
                             .earlier = found->second };
}

LendingPaths::Conflict LendingPaths::findLoan(LentPlace const& place, LentFor use) const
{
    auto const found = std::ranges::find_if(_loans, [&](Loan const& loan) {
        return (use == LentFor::Changing || loan.use == LentFor::Changing) && loan.place.overlaps(place);
    });
    if (found == _loans.end())
        return std::nullopt;
    return LendingConflict { .kind = found->use == LentFor::Changing ? LendingConflict::Kind::LentToChange
                                                                     : LendingConflict::Kind::LentToLook,
                             .place = found->place,
                             .earlier = found->range };
}

LendingPaths::Conflict LendingPaths::look(LentPlace const& place) const
{
    if (!_isReachable)
        return std::nullopt;
    return findGone(place).or_else([&] { return findLoan(place, LentFor::Looking); });
}

LendingPaths::Conflict LendingPaths::lend(LentPlace const& place, LentFor use, SourceRange const& range)
{
    if (!_isReachable)
        return std::nullopt;
    auto conflict = findGone(place).or_else([&] { return findLoan(place, use); });
    if (!conflict)
        _loans.push_back({ .place = place, .use = use, .range = range });
    return conflict;
}

LendingPaths::Conflict LendingPaths::take(LentPlace const& place, SourceRange const& range)
{
    if (!_isReachable)
        return std::nullopt;
    auto conflict = findGone(place).or_else([&] { return findLoan(place, LentFor::Changing); });
    if (!conflict)
        _gone.emplace(place, range);
    return conflict;
}

LendingPaths::Conflict LendingPaths::put(LentPlace const& place)
{
    if (!_isReachable)
        return std::nullopt;
    auto conflict = findLoan(place, LentFor::Changing);
    // Into something that is gone as a whole, no part can be put. In a list, the new element may be another
    // one than the one that is gone.
    if (!conflict)
        for (auto const& [gone, range]: _gone)
            if (gone != place && gone.contains(place))
                conflict =
                    LendingConflict { .kind = LendingConflict::Kind::Gone, .place = gone, .earlier = range };
    if (!conflict && !std::ranges::contains(place.parts, LentPlace::Element))
        std::erase_if(_gone, [&](auto const& each) { return place.contains(each.first); });
    return conflict;
}

void LendingPaths::forget(LentName const& name)
{
    std::erase_if(_gone, [&](auto const& each) { return each.first.name == name; });
}

void LendingPaths::leave()
{
    _isReachable = false;
    _gone.clear();
}

bool LendingPaths::join(LendingPaths const& other)
{
    if (!other._isReachable)
        return false;
    if (!_isReachable)
    {
        _isReachable = true;
        _gone = other._gone;
        return true;
    }
    auto const before = _gone.size();
    _gone.insert(other._gone.begin(), other._gone.end());
    return _gone.size() != before;
}

} // namespace endo::frontend
