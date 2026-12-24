// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <format>
#include <iterator>
#include <ranges>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>

#include <frontend/check/OwnershipAnalysis.hpp>
#include <frontend/syntax/LostNames.hpp>

/// What an arm finishes, and what it only gives on.
namespace endo::frontend
{

using typedtree::LocalId;

ArmEnd OwnershipAnalysis::endOf(syntax::Arm const& arm, syntax::Expr const& subject, ArmPlace place)
{
    auto const& body = *arm.body;
    auto found = ArmValues {};
    addValues(*arm.pattern, subject, found);
    if (found.mixed)
        _reports.error(arm.pattern->range,
                       std::format("one alternative takes '{}' from '{}', which keeps it, and another one "
                                   "takes a new value that is {} here",
                                   std::get<syntax::NamePattern>(found.mixed->name->node).name,
                                   rootName(*found.mixed->owner),
                                   kindIn(found.mixed->name->id, subject.id).participle),
                       "write an arm for each of them");

    auto const paths =
        ArmPaths { _file, holdTest(), [&](syntax::Expr const& function) { return isFinishing(function); } };
    auto end = ArmEnd {};
    auto isReported = false;
    for (auto& finished: found.finishes)
    {
        auto values = std::vector<ArmValue> {};
        auto names = ClosedNames {};
        for (auto const& value: found.values)
            if (std::ranges::contains(value.locals, finished.names.front()))
            {
                values.push_back(armValueOf(found, value));
                names.insert_range(value.names);
            }
        auto const isGivenOut =
            std::ranges::any_of(closedResultsOf(_file, body, names, holdTest()),
                                [](ClosedResult const& result) { return result.how != GivenAs::Later; });
        auto const canLeave = isGivenOut && std::ranges::any_of(values, [&](ArmValue const& value) {
                                  return paths.canLeave(body, value);
                              });
        auto const isHandled = isGivenOut && std::ranges::all_of(values, [&](ArmValue const& value) {
                                   return paths.isHandled(body, value);
                               });
        if (isHandled && !canLeave)
        {
            std::ranges::copy(names | std::views::keys, std::inserter(end.givenOn, end.givenOn.end()));
            continue;
        }
        // One error is enough for an arm.
        isReported = isReported || reportFinished(body, names, canLeave && isHandled, *finished.kind);
        end.finishes.push_back(std::move(finished));
    }
    if (!found.mixed)
        warnOfArm(arm, found, place);
    return end;
}

ArmValue OwnershipAnalysis::armValueOf(ArmValues const& found, ArmValues::Value const& value)
{
    auto result = ArmValue {};
    for (auto const name: value.names | std::views::keys)
    {
        result.names.insert(name);
        auto const isIn = [&](auto const& other) {
            return other.names.contains(name);
        };
        auto const canHaveOne = [&](ArmValues::Open const& other) {
            return isIn(other) && canHold(other.pattern->id);
        };
        if (std::ranges::count_if(found.values, isIn) == 1 && std::ranges::none_of(found.kept, isIn)
            && std::ranges::none_of(found.unnamed, canHaveOne))
            result.onlyHolders.insert(name);
    }
    return result;
}

bool OwnershipAnalysis::reportFinished(syntax::Expr const& body,
                                       ClosedNames const& names,
                                       bool canLeave,
                                       OwnedKind const& kind)
{
    auto const results = closedResultsOf(_file, body, names, holdTest());
    if (results.empty())
        return false;
    auto const& [range, name, how] = results.front();
    auto const hint = [&] {
        switch (how)
        {
            case GivenAs::Later:
                return std::format("read what is needed into a list first, or give '{}' out too", name);
            case GivenAs::Part: return std::format("give on '{}' itself, which the pattern names", name);
            case GivenAs::Whole: break;
        }
        return canLeave
                   ? std::format(
                         "take apart with 'match' what can leave with '?', and write '{} {}' where it is "
                         "not given out",
                         kind.finishedBy,
                         name)
                   : std::format(
                         "write '{} {}' in each path that does not give it out", kind.finishedBy, name);
    }();
    _reports.error(range,
                   std::format("'{}' is {} at the end of this arm{}",
                               name,
                               kind.participle,
                               how == GivenAs::Later ? ", and this runs later" : ""),
                   hint);
    return true;
}

void OwnershipAnalysis::addValues(syntax::Pattern const& pattern,
                                  syntax::Expr const& subject,
                                  ArmValues& found)
{
    if (auto const* const paren = std::get_if<syntax::Paren>(&subject.node))
    {
        addValues(pattern, *paren->inner, found);
        return;
    }
    auto const* const named = std::get_if<syntax::AsPattern>(&pattern.node);
    auto const isName = named != nullptr || std::holds_alternative<syntax::NamePattern>(pattern.node);
    if (auto const* const kind = isName ? kindOf(pattern.id) : nullptr)
    {
        addNamed(pattern, subject, *kind, found);
        return;
    }
    // `match (a, b) with` only looks at both; each has an owner of its own.
    auto const* const parts = std::get_if<syntax::TuplePattern>(&pattern.node);
    auto const* const values = std::get_if<syntax::Tuple>(&subject.node);
    if (parts != nullptr && values != nullptr)
    {
        for (auto const& [part, value]: std::views::zip(parts->elements, values->elements))
            addValues(*part, *value, found);
        return;
    }
    if (named != nullptr)
    {
        auto const* const holder = localOf(named->name->id);
        if (holder != nullptr)
            found.around.push_back(*holder);
        addValues(*named->pattern, subject, found);
        if (holder != nullptr)
            found.around.pop_back();
        return;
    }
    if (isName || std::holds_alternative<syntax::WildcardPattern>(pattern.node))
    {
        auto names = ClosedNames {};
        for (auto const holder: found.around)
            names.emplace(holder, std::string {});
        if (auto const* const local = isName ? localOf(pattern.id) : nullptr)
            names.emplace(*local, std::string {});
        found.unnamed.push_back({ .pattern = &pattern, .subject = &subject, .names = std::move(names) });
        return;
    }
    syntax::forEachChild(pattern, [&](auto const& child) {
        if constexpr (std::is_same_v<std::remove_cvref_t<decltype(child)>, syntax::Pattern>)
            addValues(child, subject, found);
    });
}

void OwnershipAnalysis::addNamed(syntax::Pattern const& pattern,
                                 syntax::Expr const& subject,
                                 OwnedKind const& kind,
                                 ArmValues& found)
{
    // All names in it are names of this one value. Another alternative may have listed one of them.
    auto const* const owner = ownerOf(subject);
    auto locals = std::vector<LocalId> {};
    auto names = ClosedNames {};
    syntax::forEachName(pattern, [&](syntax::Pattern const& name) {
        auto const* const local = localOf(name.id);
        if (local == nullptr || std::ranges::contains(locals, *local))
            return;
        auto const& text = std::get<syntax::NamePattern>(name.node).name;
        if (names.empty())
            for (auto const holder: found.around)
                names.emplace(holder, text);
        names.emplace(*local, text);
        locals.push_back(*local);
        auto const* const known = found.owners.emplace(*local, owner).first->second;
        if (!found.mixed && (known == nullptr) != (owner == nullptr))
            found.mixed = { .name = &name, .owner = owner == nullptr ? known : owner };
    });
    if (locals.empty())
        return; // Its name has an error.
    if (owner != nullptr)
    {
        found.kept.push_back({ .pattern = &pattern, .subject = &subject, .names = std::move(names) });
        return;
    }
    auto const isListed = std::ranges::any_of(found.finishes, [&](FinishedValue const& each) {
        return std::ranges::contains(locals, each.names.front());
    });
    if (!isListed)
        found.finishes.push_back({ .kind = &kind, .names = locals });
    found.values.push_back({ .locals = std::move(locals), .names = std::move(names) });
}

} // namespace endo::frontend
