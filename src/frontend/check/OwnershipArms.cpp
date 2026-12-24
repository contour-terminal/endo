// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <format>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>

#include <frontend/check/OwnedPaths.hpp>
#include <frontend/check/OwnershipAnalysis.hpp>
#include <frontend/check/ValueParts.hpp>
#include <frontend/syntax/LostNames.hpp>

/// What an arm finishes, and what it only gives on.
namespace endo::frontend
{

using typedtree::LocalId;

OwnershipAnalysis::FoundEnd OwnershipAnalysis::endOf(syntax::Arm const& arm,
                                                     syntax::Expr const& subject,
                                                     ArmPlace place)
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
                                   _values.kindIn(found.mixed->name->id, subject.id).participle),
                       "write an arm for each of them");

    auto result = FoundEnd {};
    for (auto& finished: found.finishes)
    {
        auto values = std::vector<ClosedNames> {};
        for (auto const& value: found.values)
            if (std::ranges::contains(value.locals, finished.names.front()))
                values.push_back(withOtherNames(_file, body, namesOf(found, value), _tests));
        if (outcomeOf(body, values, *finished.kind) == Outcome::Finished)
        {
            result.end.finishes.push_back(std::move(finished));
            continue;
        }
        for (auto const& names: values)
            result.newNames.insert_range(names | std::views::keys);
        for (auto const& value: found.values)
            if (std::ranges::contains(value.locals, finished.names.front()))
                result.end.givenOn.insert_range(value.names | std::views::keys);
    }
    if (!found.mixed)
        warnOfArm(arm, found, place);
    return result;
}

OwnershipAnalysis::Outcome OwnershipAnalysis::outcomeOf(syntax::Expr const& body,
                                                        std::span<ClosedNames const> values,
                                                        OwnedKind const& kind)
{
    auto names = ClosedNames {};
    for (auto const& value: values)
        names.insert_range(value);
    auto const results = closedResultsOf(_file, body, names, _tests);
    auto const isGivenOut = [](ClosedResult const& result) {
        return result.how != GivenAs::Later;
    };
    if (std::ranges::none_of(results, isGivenOut))
    {
        reportFinished(body, results, false, kind);
        warnOfComputed(body, names, kind);
        return Outcome::Finished;
    }

    auto isHandled = true;
    auto canLeave = false;
    for (auto const& value: values)
    {
        auto paths = OwnedPaths { _file, value, _tests };
        paths.follow(body);
        isHandled = isHandled && paths.isHandled();
        canLeave = canLeave || paths.canLeave();
        if (paths.canBeFinished())
        {
            auto const place = std::ranges::find_if(results, [&](ClosedResult const& result) {
                return isGivenOut(result) && paths.canBeFinishedAt(result.node);
            });
            auto const& [range, name, how, node] = place == results.end() ? results.front() : *place;
            reportArm(body,
                      range,
                      std::format("'{}' may be {} here already", name, kind.participle),
                      std::format("{} it in each path that does not give it out", kind.verb));
        }
        for (auto const* const again: paths.again())
            for (auto const& [range, name, how, node]: closedResultsOf(_file, *again, value, _tests))
                reportArm(body,
                          range,
                          std::format("'{}' is given out twice", name),
                          "a value has one owner: give it out once");
    }
    if (isHandled && !canLeave)
        return Outcome::GivenOn;
    reportFinished(body, results, isHandled, kind);
    return Outcome::Finished;
}

ClosedNames OwnershipAnalysis::namesOf(ArmValues const& found, ArmValues::Value const& value)
{
    auto result = value.names;
    for (auto& [name, known]: result)
    {
        auto const isIn = [&, local = name](auto const& other) {
            return other.names.contains(local);
        };
        auto const canHaveOne = [&](ArmValues::Open const& other) {
            return isIn(other) && _values.canHold(other.pattern->id);
        };
        if (std::ranges::count_if(found.values, isIn) == 1 && std::ranges::none_of(found.kept, isIn)
            && std::ranges::none_of(found.unnamed, canHaveOne))
            known.holds = ClosedName::Holds::OnlyThis;
    }
    return result;
}

void OwnershipAnalysis::reportArm(syntax::Expr const& body,
                                  SourceRange range,
                                  std::string message,
                                  std::string hint)
{
    if (_wrongArms.insert(body.id).second)
        _reports.error(range, std::move(message), std::move(hint));
}

void OwnershipAnalysis::reportFinished(syntax::Expr const& body,
                                       std::span<ClosedResult const> results,
                                       bool canLeave,
                                       OwnedKind const& kind)
{
    if (results.empty())
        return;
    auto const& [range, name, how, node] = results.front();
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
    reportArm(body,
              range,
              std::format("'{}' is {} at the end of this arm{}",
                          name,
                          kind.participle,
                          how == GivenAs::Later ? ", and this runs later" : ""),
              hint);
}

void OwnershipAnalysis::warnOfComputed(syntax::Expr const& body,
                                       ClosedNames const& names,
                                       OwnedKind const& kind)
{
    for (auto const& [range, name, function]: computedResultsOf(_file, body, names, _tests))
    {
        auto const& named = functionIn(*function);
        auto const* const known = std::get_if<syntax::Name>(&named.node);
        auto const* const field = std::get_if<syntax::Field>(&named.node);
        auto const text = known != nullptr   ? std::format("'{}'", known->name)
                          : field != nullptr ? std::format("'{}'", field->name)
                                             : std::string { "the function" };
        warn(function->id,
             range,
             std::format(
                 "'{}' is {} at the end of this arm, and {} may give it out", name, kind.participle, text),
             std::format("give on '{}' itself, or let {} make a value of its own", name, text));
    }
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
    if (auto const* const kind = isName ? _values.kindOf(pattern.id) : nullptr)
    {
        addNamed(pattern, subject, *kind, found);
        return;
    }
    // `match (a, b) with` only looks at both; each has an owner of its own.
    auto const* const parts = std::get_if<syntax::TuplePattern>(&pattern.node);
    auto const* const values = std::get_if<syntax::Tuple>(&subject.node);
    if (parts != nullptr && values != nullptr)
    {
        for (auto const& [index, part, value]:
             std::views::zip(std::views::iota(std::size_t { 0 }), parts->elements, values->elements))
            addPart(*part, *value, std::to_string(index), found);
        return;
    }
    if (named != nullptr)
    {
        auto const* const holder = _values.localOf(named->name->id);
        if (holder != nullptr)
            found.around.push_back({ .local = *holder, .part = {} });
        addValues(*named->pattern, subject, found);
        if (holder != nullptr)
            found.around.pop_back();
        return;
    }
    if (isName || std::holds_alternative<syntax::WildcardPattern>(pattern.node))
    {
        auto names = ClosedNames {};
        for (auto const& holder: found.around)
            names.emplace(holder.local, ClosedName { .text = {}, .part = holder.part });
        if (auto const* const local = isName ? _values.localOf(pattern.id) : nullptr)
            names.emplace(*local, ClosedName {});
        found.unnamed.push_back({ .pattern = &pattern, .subject = &subject, .names = std::move(names) });
        return;
    }
    if (parts != nullptr)
    {
        for (auto const& [index, part]: std::views::zip(std::views::iota(std::size_t { 0 }), parts->elements))
            addPart(*part, subject, std::to_string(index), found);
        return;
    }
    if (auto const* const record = std::get_if<syntax::RecordPattern>(&pattern.node))
    {
        for (auto const& field: record->fields)
            addPart(*field.pattern, subject, field.name, found);
        return;
    }
    auto const isChoice = std::holds_alternative<syntax::OrPattern>(pattern.node);
    syntax::forEachChild(pattern, [&](auto const& child) {
        if constexpr (std::is_same_v<std::remove_cvref_t<decltype(child)>, syntax::Pattern>)
        {
            if (isChoice)
                addValues(child, subject, found);
            else
                addPart(child, subject, std::nullopt, found);
        }
    });
}

void OwnershipAnalysis::addPart(syntax::Pattern const& pattern,
                                syntax::Expr const& subject,
                                std::optional<std::string> const& name,
                                ArmValues& found)
{
    auto outside = found.around;
    for (auto& holder: found.around)
        if (!std::exchange(holder.isInside, true))
            holder.part = name;
    addValues(pattern, subject, found);
    found.around = std::move(outside);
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
        auto const* const local = _values.localOf(name.id);
        if (local == nullptr || std::ranges::contains(locals, *local))
            return;
        auto const& text = std::get<syntax::NamePattern>(name.node).name;
        if (names.empty())
            for (auto const& holder: found.around)
                names.emplace(holder.local, ClosedName { .text = text, .part = holder.part });
        names.emplace(*local, ClosedName { .text = text });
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
