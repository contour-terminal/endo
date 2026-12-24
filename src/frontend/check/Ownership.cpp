// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <format>
#include <functional>
#include <ranges>
#include <utility>
#include <variant>

#include <frontend/check/KeptValues.hpp>
#include <frontend/check/OwnershipAnalysis.hpp>
#include <frontend/check/ValueParts.hpp>
#include <frontend/syntax/LostNames.hpp>

namespace endo::frontend
{

Ownership findOwnership(RuleInput const& input, Reports& reports)
{
    return OwnershipAnalysis { input, reports }.run();
}

OwnershipAnalysis::OwnershipAnalysis(RuleInput const& input, Reports& reports):
    _file { input.file },
    _reports { reports },
    _values { input },
    _tests { .canHold = [this](syntax::NodeId node) { return _values.canHold(node); },
             .passesOn = [this](syntax::Expr const& call) { return passesOn(call); },
             .isClosing = [this](syntax::Expr const& function) { return _values.isFinishing(function); } }
{
}

Ownership OwnershipAnalysis::run() &&
{
    visitAll(_file.resolved.file);
    return std::move(_result);
}

// {{{ The walk

void OwnershipAnalysis::found(syntax::Pattern const& name, syntax::NamePattern const& /*node*/)
{
    _values.define(name);
    if (auto const* const local = _values.localOf(name.id))
    {
        _givenOn.erase(*local);
        _newElements.erase(*local);
    }
}

void OwnershipAnalysis::found(syntax::Stmt const& /*statement*/, syntax::Let const& let)
{
    // Each definition of a `let rec … and` can use the later ones.
    for (auto const& binding: let.bindings)
        if (auto const* const name = std::get_if<syntax::NamePattern>(&binding.target->node))
            found(*binding.target, *name);
}

void OwnershipAnalysis::visitExpr(syntax::Expr const& expr)
{
    if (auto const* const match = std::get_if<syntax::Match>(&expr.node))
        visitArms(match->arms, *match->subject, ArmsOf::Match);
    else if (auto const* const attempt = std::get_if<syntax::TryWith>(&expr.node))
        visitArms(attempt->arms, *attempt->body, ArmsOf::Try);
    else
        this->RuleWalk::visit(expr);
    warnOfUnfinished(expr);
}

void OwnershipAnalysis::visitArms(std::span<syntax::Arm const> arms,
                                  syntax::Expr const& subject,
                                  ArmsOf whole)
{
    visit(subject);
    for (auto const& arm: arms)
    {
        auto const inMatch = &arm == &arms.front() ? ArmPlace::First : ArmPlace::Later;
        visit(*arm.pattern);
        if (arm.guard)
            visit(*arm.guard);
        auto [end, newNames] = endOf(arm, subject, whole == ArmsOf::Try ? ArmPlace::Try : inMatch);
        visit(*arm.body);
        // Only what gets the value of the arm has something new; until then, it belongs to the names.
        _givenOn.insert_range(newNames);
        if (!end.finishes.empty() || !end.givenOn.empty())
            _result.arms.insert_or_assign(arm.pattern->id, std::move(end));
    }
}

// }}}
// {{{ What is new

syntax::Expr const& OwnershipAnalysis::rootOf(syntax::Expr const& kept) const
{
    auto const* source = &kept;
    while (true)
    {
        auto const* const paren = std::get_if<syntax::Paren>(&source->node);
        auto const* const index = std::get_if<syntax::Index>(&source->node);
        auto const* const field = std::get_if<syntax::Field>(&source->node);
        if (paren != nullptr)
            source = paren->inner.get();
        else if (index != nullptr)
            source = index->base.get();
        else if (field != nullptr && _values.targetOf(source->id) == nullptr)
            source = field->base.get();
        else // `M.x` is a name too.
            return *source;
    }
}

std::string_view OwnershipAnalysis::rootName(syntax::Expr const& kept) const
{
    auto const& root = rootOf(kept);
    if (auto const* const field = std::get_if<syntax::Field>(&root.node))
        return field->name;
    auto const* const name = std::get_if<syntax::Name>(&root.node);
    return name == nullptr ? std::string_view { "_" } : std::string_view { name->name };
}

syntax::Expr const* OwnershipAnalysis::ownerOf(syntax::Expr const& expr)
{
    auto const isPropertyRead = [&](Target const& name) {
        return _values.isPropertyRead(name);
    };
    // `None` is a name too, but not that of a value which something else finishes.
    auto const* const target = _values.targetOf(expr.id);
    if ((target != nullptr && std::holds_alternative<CaseRef>(*target)) || !_values.canHold(expr.id))
        return nullptr;
    if (isKept(_file, expr, isPropertyRead))
    {
        auto const* const local = _values.localOf(rootOf(expr).id);
        auto const isNew = local != nullptr && (_newElements.contains(*local) || _givenOn.contains(*local));
        return isNew ? nullptr : &expr;
    }
    for (auto const* const value: valuesIn(_file, expr, CallResult::MayBeArgument))
        if (auto const* const owner = _values.isFunction(value->id) ? ownerInside(*value) : ownerOf(*value))
            return owner;

    auto const* const comprehension = std::get_if<syntax::Comprehension>(&expr.node);
    if (comprehension == nullptr)
        return nullptr;
    // What it runs over is new, and so are the elements that its body names.
    auto const elements = comprehension->generators
                          | std::views::transform([](auto const& each) { return each.pattern.get(); })
                          | std::ranges::to<std::vector<syntax::Pattern const*>>();
    return ownerWithNew(elements, *comprehension->body);
}

syntax::Expr const* OwnershipAnalysis::ownerInside(syntax::Expr const& function)
{
    auto const* const lambda = std::get_if<syntax::Lambda>(&functionIn(function).node);
    if (lambda == nullptr)
        return nullptr;
    // What it is given is looked at where that comes from.
    auto const parameters = lambda->parameters
                            | std::views::transform([](auto const& each) { return each.pattern.get(); })
                            | std::ranges::to<std::vector<syntax::Pattern const*>>();
    return ownerWithNew(parameters, *lambda->body);
}

syntax::Expr const* OwnershipAnalysis::ownerWithNew(std::span<syntax::Pattern const* const> patterns,
                                                    syntax::Expr const& body)
{
    auto outside = _newElements;
    for (auto const* const pattern: patterns)
        syntax::forEachName(*pattern, [&](syntax::Pattern const& name) {
            if (auto const* const element = _values.localOf(name.id))
                _newElements.insert(*element);
        });
    auto const* const owner = ownerOf(body);
    _newElements = std::move(outside);
    return owner;
}

bool OwnershipAnalysis::makesNew(syntax::Expr const& function)
{
    auto const& named = functionIn(function);
    if (auto const* const lambda = std::get_if<syntax::Lambda>(&named.node))
        return canBeNew(*lambda->body);
    if (auto const* const lambda = std::get_if<syntax::PlaceholderLambda>(&named.node))
        return canBeNew(*lambda->body);
    if (auto const* const both = std::get_if<syntax::Binary>(&named.node);
        both != nullptr
        && (both->op == syntax::BinaryOp::ComposeForward || both->op == syntax::BinaryOp::ComposeBackward))
        return makesNew(*both->left) || makesNew(*both->right);
    return _values.declaresNew(named);
}

bool OwnershipAnalysis::passesOn(syntax::Expr const& call)
{
    // A function that is passed on can make the values, as in `map (fun name -> File.open name "r") names`.
    return _values.passesOn(call) && std::ranges::none_of(givenIn(_file, call), [&](auto const* argument) {
               return _values.isFunction(argument->id) && makesNew(*argument);
           });
}

bool OwnershipAnalysis::canBeNew(syntax::Expr const& expr)
{
    auto const isPropertyRead = [&](Target const& name) {
        return _values.isPropertyRead(name);
    };
    auto const* const target = _values.targetOf(expr.id);
    if ((target != nullptr && std::holds_alternative<CaseRef>(*target)) || !_values.canHold(expr.id))
        return false;
    if (target != nullptr && _values.isPropertyRead(*target))
        return true;
    if (isKept(_file, expr, isPropertyRead))
        return ownerOf(expr) == nullptr;
    auto const canGiveNew = [&](syntax::Expr const* value) {
        return _values.isFunction(value->id) ? makesNew(*value) : canBeNew(*value);
    };
    if (auto const* const callee = calleeOf(_file, expr))
        return makesNew(*callee) || std::ranges::any_of(givenIn(_file, expr), canGiveNew);
    if (auto const* const list = std::get_if<syntax::Comprehension>(&expr.node);
        list != nullptr && canBeNew(*list->body))
        return true;
    return std::ranges::any_of(valuesIn(_file, expr, CallResult::MayBeArgument), canGiveNew);
}

// }}}

} // namespace endo::frontend
