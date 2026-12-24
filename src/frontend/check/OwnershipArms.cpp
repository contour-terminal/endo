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

ArmEnd OwnershipAnalysis::endOf(syntax::Arm const& arm,
                                syntax::Expr const& subject,
                                ArmPlace place,
                                Stays inGuards)
{
    auto const& body = *arm.body;
    auto found = ArmValues { .isTry = place == ArmPlace::Try };
    addValues(*arm.pattern, subject, found);
    if (found.mixed)
        _reports.error(arm.pattern->range,
                       std::format("one alternative takes '{}' from '{}', which keeps it, and another one "
                                   "takes a new value that is {} here",
                                   std::get<syntax::NamePattern>(found.mixed->name->node).name,
                                   found.mixed->owner,
                                   _values.kindIn(found.mixed->name->id, subject.id).participle),
                       "write an arm for each of them");

    auto result = ArmEnd {};
    for (auto& finished: found.finishes)
    {
        auto const isUnsure = [&](ArmValues::Open const& other) {
            return std::ranges::any_of(finished.names,
                                       [&](LocalId local) { return other.names.contains(local); });
        };
        if (std::ranges::any_of(found.unsure, isUnsure))
            continue; // Another alternative takes a value of somebody else under this name.
        auto values = std::vector<ClosedNames> {};
        auto code = std::vector<LocalId> {};
        auto kept = Kept::Never;
        for (auto const& value: found.values)
            if (std::ranges::contains(value.locals, finished.names.front()))
            {
                values.push_back(withOtherNames(_file, body, namesOf(found, value), _tests));
                for (auto const& [local, source]: found.code)
                    if (source == value.subject)
                        code.push_back(local);
                if (auto const each = keptIn(body, value); kept == Kept::Never || each == Kept::Unsure)
                    kept = each;
            }
        auto outcome = outcomeOf(body, values, code, kept, *finished.kind);
        if (outcome == Outcome::Finished && inGuards != Stays::Never)
            outcome = Outcome::NotSure;
        switch (outcome)
        {
            case Outcome::Finished: result.finishes.push_back(std::move(finished)); break;
            case Outcome::GivenOn:
                for (auto const& value: found.values)
                    if (std::ranges::contains(value.locals, finished.names.front()))
                        result.givenOn.insert_range(value.names | std::views::keys);
                break;
            case Outcome::NotSure: {
                auto const& value = *std::ranges::find_if(found.values, [&](ArmValues::Value const& each) {
                    return std::ranges::contains(each.locals, finished.names.front());
                });
                auto const& name = value.names.at(value.locals.front()).text;
                if (!isFinishedIn(body, values))
                    warnOfUnknown(value.pattern->id, value.pattern->range, name, *finished.kind, true);
                else if (inGuards == Stays::Possibly || !isLentOnly(body, value))
                    warn(value.pattern->id,
                         value.pattern->range,
                         std::format("'{}' is {} in this arm, which may give it out",
                                     name,
                                     finished.kind->participle),
                         std::format("{} it in the caller", finished.kind->verb));
                break;
            }
        }
    }
    if (!found.mixed)
        warnOfArm(arm, found, place);
    return result;
}

bool OwnershipAnalysis::isFinishedIn(syntax::Expr const& body, std::span<ClosedNames const> values) const
{
    return std::ranges::all_of(values, [&](ClosedNames const& value) {
        auto paths = OwnedPaths { _file, value, _tests };
        paths.follow(body);
        return paths.isFinished();
    });
}

bool OwnershipAnalysis::isLentOnly(syntax::Expr const& body, ArmValues::Value const& value)
{
    auto const locals = value.names | std::views::keys | std::ranges::to<std::vector>();
    return !_values.holdsCode(body.id) && _sources.isGivenByCallerOnly(body, locals)
           && _sources.staysAfter(body, locals) != Stays::Possibly;
}

Kept OwnershipAnalysis::keptIn(syntax::Expr const& body, ArmValues::Value const& value)
{
    auto locals = value.locals;
    for (auto const& [holder, name]: value.names)
        if (!std::ranges::contains(locals, holder)
            && !(name.part && usesOnlyOtherParts(body, holder, *name.part)))
            locals.push_back(holder);
    return _sources.keptIn(body, locals);
}

bool OwnershipAnalysis::usesOnlyOtherParts(syntax::Expr const& body,
                                           LocalId holder,
                                           std::string_view part) const
{
    auto const* const local = rootLocalOf(_file, body);
    if (local != nullptr && local->local == holder)
    {
        auto const used = firstPartOf(body);
        return used && *used != part;
    }
    auto isOther = true;
    auto const visit = [&](this auto const& self, auto const& child) -> void {
        if constexpr (std::is_same_v<std::remove_cvref_t<decltype(child)>, syntax::Expr>)
            isOther = isOther && usesOnlyOtherParts(child, holder, part);
        else
            syntax::forEachChild(child, self);
    };
    syntax::forEachChild(body, visit);
    return isOther;
}

OwnershipAnalysis::Outcome OwnershipAnalysis::outcomeOf(syntax::Expr const& body,
                                                        std::span<ClosedNames const> values,
                                                        std::span<LocalId const> code,
                                                        Kept kept,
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
        if ((kept != Kept::Never && kept != Kept::Nothing)
            || (results.empty() && canBeUsedLater(_file, body, names, code, _tests)))
            return Outcome::NotSure;
        reportFinished(body, results, false, kind);
        return Outcome::Finished;
    }

    auto isHandled = true;
    auto canLeave = false;
    auto isGivenTwice = false;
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
        if (!paths.isGivenTwice())
            continue;
        isGivenTwice = true;
        for (auto const* const again: paths.again())
            for (auto const& [range, name, how, node]: closedResultsOf(_file, *again, value, _tests))
                if (std::ranges::contains(results, node, &ClosedResult::node))
                    reportArm(body,
                              range,
                              std::format("'{}' is given out twice", name),
                              std::format("only one owner can {} it: give it out once", kind.verb));
    }
    if (isHandled && !canLeave)
        return kept == Kept::Unsure && !isGivenTwice ? Outcome::NotSure : Outcome::GivenOn;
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
            && std::ranges::none_of(found.unsure, isIn) && std::ranges::none_of(found.unnamed, canHaveOne))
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

void OwnershipAnalysis::addCode(syntax::Pattern const& name, syntax::Expr const& subject, ArmValues& found)
{
    if (auto const* const local = _values.localOf(name.id); local != nullptr && _values.canHoldCode(name.id))
        found.code.push_back({ .local = *local, .subject = &subject });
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
    // The same holds for the fields of a record that is written there.
    auto const* const fields = std::get_if<syntax::RecordPattern>(&pattern.node);
    auto const* const written = std::get_if<syntax::Record>(&subject.node);
    if (fields != nullptr && written != nullptr)
    {
        for (auto const& field: fields->fields)
        {
            auto const value = std::ranges::find(written->fields, field.name, &syntax::FieldInit::name);
            if (value != written->fields.end())
                addPart(*field.pattern, *value->value, field.name, found);
        }
        return;
    }
    // It also holds for `match Some a with` and `match [a; b] with`.
    if (auto const* const part = std::get_if<syntax::ConstructorPattern>(&pattern.node);
        part != nullptr && part->argument)
        if (auto const* const callee = calleeOf(_file, subject))
            if (auto const* const made = caseOf(_file, *callee); made != nullptr && made->name == part->name)
                if (auto const given = givenIn(_file, subject); given.size() == 1)
                {
                    addPart(*part->argument, *given.front(), std::nullopt, found);
                    return;
                }
    auto const* const elements = std::get_if<syntax::ListPattern>(&pattern.node);
    auto const* const list = std::get_if<syntax::List>(&subject.node);
    if (elements != nullptr && list != nullptr && elements->elements.size() == list->elements.size())
    {
        for (auto const& [part, value]: std::views::zip(elements->elements, list->elements))
            addPart(*part, *value, std::nullopt, found);
        return;
    }
    if (named != nullptr)
    {
        auto const* const holder = _values.localOf(named->name->id);
        if (holder != nullptr)
            found.around.push_back({ .local = *holder, .part = {} });
        addCode(*named->name, subject, found);
        addValues(*named->pattern, subject, found);
        if (holder != nullptr)
            found.around.pop_back();
        return;
    }
    if (isName || std::holds_alternative<syntax::WildcardPattern>(pattern.node))
    {
        if (isName)
            addCode(pattern, subject, found);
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
    auto origin = _sources.originOf(subject);
    if (found.isTry)
        origin.kind = Origin::Kind::NotSure; // It can come from anywhere in the body.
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
        auto const& known = found.origins.emplace(*local, origin).first->second;
        auto const isBelonging = [](Origin const& one, Origin const& other) {
            return one.kind == Origin::Kind::Belongs && other.kind == Origin::Kind::New;
        };
        if (!found.mixed && (isBelonging(known, origin) || isBelonging(origin, known)))
            found.mixed = { .name = &name, .owner = known.owner.empty() ? origin.owner : known.owner };
    });
    if (locals.empty())
        return; // Its name has an error.
    if (origin.kind != Origin::Kind::New)
    {
        auto& others = origin.kind == Origin::Kind::Belongs ? found.kept : found.unsure;
        others.push_back({ .pattern = &pattern, .subject = &subject, .names = std::move(names) });
        return;
    }
    auto const isListed = std::ranges::any_of(found.finishes, [&](FinishedValue const& each) {
        return std::ranges::contains(locals, each.names.front());
    });
    if (!isListed)
        found.finishes.push_back({ .kind = &kind, .names = locals });
    found.values.push_back(
        { .pattern = &pattern, .subject = &subject, .locals = std::move(locals), .names = std::move(names) });
}

} // namespace endo::frontend
