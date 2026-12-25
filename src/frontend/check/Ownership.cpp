// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <format>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/check/Lending.hpp>
#include <frontend/check/OwnershipAnalysis.hpp>
#include <frontend/check/ValueParts.hpp>
#include <frontend/syntax/LostNames.hpp>

namespace endo::frontend
{

Ownership findOwnership(RuleInput const& input, Reports& reports)
{
    auto ownership = OwnershipAnalysis { input, reports }.run();
    // Who takes a value over is known from the functions.
    auto withFunctions = input;
    withFunctions.ownership = &ownership;
    if (mentionsLending(input))
        ownership.ends = findLendingMistakes(withFunctions, reports);
    return ownership;
}

OwnershipAnalysis::OwnershipAnalysis(RuleInput const& input, Reports& reports):
    _file { input.file },
    _reports { reports },
    _values { input },
    _sources { input.file, _values },
    _tests { .canHold = [this](syntax::NodeId node) { return _values.canHold(node); },
             .isKnownToHold = [this](syntax::NodeId node) { return _values.isKnownToHold(node); },
             .givenOnBy = [this](syntax::Expr const& call) { return _sources.givenOnBy(call); },
             .holdsCode = [this](syntax::NodeId node) { return _values.holdsCode(node); },
             .canHoldCode = [this](syntax::NodeId node) { return _values.canHoldCode(node); },
             .isClosing = [this](syntax::Expr const& function) { return _values.isFinishing(function); },
             .canStay =
                 [this](syntax::Expr const& expr, std::span<typedtree::LocalId const> locals) {
                     return _sources.staysAfter(expr, locals) != Stays::Never;
                 } }
{
}

Ownership OwnershipAnalysis::run() &&
{
    visitAll(_file.resolved.file);
    _result.functions = _sources.functions();
    return std::move(_result);
}

// {{{ The walk

void OwnershipAnalysis::found(syntax::Stmt const& /*statement*/, syntax::Let const& let)
{
    if (let.kind != syntax::LetKind::Use)
        return;
    for (auto const& binding: let.bindings)
    {
        auto const* const kind = _values.kindOf(binding.body->id);
        if (kind == nullptr)
            continue;
        auto const origin = _sources.originOf(*binding.body);
        // What a function is given or names itself, it can take over.
        if (origin.kind != Origin::Kind::Belongs || !origin.isOutside)
            continue;
        auto const* const name = std::get_if<syntax::NamePattern>(&binding.target->node);
        warn(binding.target->id,
             binding.target->range,
             std::format("'{}' belongs to '{}', and is {} here",
                         name == nullptr ? std::string_view { "_" } : std::string_view { name->name },
                         origin.owner,
                         kind->participle),
             std::format("write 'let manual' if '{}' is still used afterwards", origin.owner));
    }
}

void OwnershipAnalysis::found(syntax::Stmt const& /*statement*/, syntax::For const& loop)
{
    if (!_values.canHold(loop.source->id))
        return;
    auto const origin = _sources.originOf(*loop.source);
    // A `seq` can stop in the middle of a round.
    if (origin.kind == Origin::Kind::New && !std::ranges::contains(around(), Surrounding::Seq))
        finishRounds(loop);
    warnOfLoop(loop, origin);
}

void OwnershipAnalysis::finishRounds(syntax::For const& loop)
{
    auto finishes = std::vector<FinishedValue> {};
    auto code = std::vector<typedtree::LocalId> {};
    syntax::forEachName(*loop.pattern, [&](syntax::Pattern const& name) {
        auto const* const kind = _values.kindOf(name.id);
        auto const* const local = _values.localOf(name.id);
        if (kind != nullptr && local != nullptr)
            finishes.push_back({ .kind = kind, .names = { *local } });
        else if (local != nullptr && _values.canHoldCode(name.id))
            code.push_back(*local);
    });
    auto names = ClosedNames {};
    for (auto const& each: finishes)
        names.emplace(each.names.front(), ClosedName {});
    if (!finishes.empty()
        && !canBeUsedLater(_file, *loop.body, withOtherNames(_file, *loop.body, names, _tests), code, _tests))
        _result.loops.insert_or_assign(loop.pattern->id, std::move(finishes));
}

void OwnershipAnalysis::visitExpr(syntax::Expr const& expr)
{
    if (auto const* const match = std::get_if<syntax::Match>(&expr.node))
        visitArms(match->arms, *match->subject, ArmsOf::Match);
    else if (auto const* const attempt = std::get_if<syntax::TryWith>(&expr.node))
        visitArms(attempt->arms, *attempt->body, ArmsOf::Try);
    else
        this->RuleWalk::visit(expr);
    if (auto const* const list = std::get_if<syntax::Comprehension>(&expr.node))
        warnOfElements(*list);
    warnOfUnfinished(expr);
}

void OwnershipAnalysis::visitArms(std::span<syntax::Arm const> arms,
                                  syntax::Expr const& subject,
                                  ArmsOf whole)
{
    visit(subject);
    auto place = whole == ArmsOf::Try ? ArmPlace::Try : ArmPlace::First;
    auto inGuards = Stays::Never;
    for (auto const& arm: arms)
    {
        visit(*arm.pattern);
        if (arm.guard)
        {
            visit(*arm.guard);
            inGuards = std::max(inGuards, _sources.staysAfter(*arm.guard, *arm.pattern));
        }
        auto end = endOf(arm, subject, place, inGuards);
        if (place == ArmPlace::First && !arm.guard && takesValue(*arm.pattern))
            place = ArmPlace::Later;
        visit(*arm.body);
        if (!end.finishes.empty() || !end.givenOn.empty())
            _result.arms.insert_or_assign(arm.pattern->id, std::move(end));
    }
}

bool OwnershipAnalysis::takesValue(syntax::Pattern const& pattern)
{
    if (std::holds_alternative<syntax::WildcardPattern>(pattern.node)
        || (std::holds_alternative<syntax::NamePattern>(pattern.node)
            && _values.localOf(pattern.id) != nullptr))
        return _values.canHold(pattern.id);
    auto isFound = false;
    syntax::forEachChild(pattern, [&](auto const& child) {
        if constexpr (std::is_same_v<std::remove_cvref_t<decltype(child)>, syntax::Pattern>)
            isFound = isFound || takesValue(child);
    });
    return isFound;
}

// }}}

} // namespace endo::frontend
