// SPDX-License-Identifier: Apache-2.0
#include <format>
#include <optional>
#include <span>
#include <utility>

#include <frontend/check/Inferrer.hpp>

/// What has several values of one type: branches, arms and the elements of lists.
namespace endo::frontend
{

namespace
{
    using typedtree::Primitive;
}

Inferrer::Joined Inferrer::inferNext(syntax::Expr const& expr, TermId type)
{
    // Only a type with a condition can become another one because of what follows.
    if (!_aliases.isIn(type))
    {
        check(expr, type);
        return { .type = type, .actual = type };
    }
    auto const actual = infer(expr);
    return { .type = _aliases.join(type, actual), .actual = actual };
}

TermId Inferrer::elementOf(TermId expected, TermKind kind)
{
    auto const type = _aliases.plain(expected);
    if (_unifier.kind(type) == kind && _unifier.kind(_unifier.part(type, 0)) != TermKind::Variable)
        return _unifier.part(type, 0);
    return fresh();
}

Inferrer::Branches Inferrer::branchesOf(TermId expected)
{
    // If a type is expected, each branch is wrong on its own; otherwise the first one decides.
    auto const isExpected = _unifier.kind(expected) != TermKind::Variable;
    return { .type = isExpected ? expected : fresh(), .isExpected = isExpected };
}

Inferrer::Branches Inferrer::branchesOf(syntax::Expr const& expr, TermId expected)
{
    auto branches = branchesOf(expected);
    if (_branchesWithYield.contains(expr.id))
        branches.hintForValue = "write 'yield' in front of the value";
    return branches;
}

void Inferrer::checkBranch(syntax::Expr const& body, Branches& branches)
{
    if (branches.isExpected)
        check(body, branches.type);
    else
        addBranch(valueOf(body).range, infer(body), branches);
}

void Inferrer::addBranch(SourceRange range, TermId type, Branches& branches)
{
    if (auto const both = _aliases.join(branches.type, type))
    {
        branches.type = *both;
        return;
    }
    auto write = TermWriter { _unifier };
    auto const isOne = [&](auto const& matches) {
        return matches(branches.type) || matches(type);
    };
    auto const hasUnit = isOne([&](TermId id) { return _unifier.is(id, Primitive::Unit); });
    auto const hasResult = isOne([&](TermId id) { return _unifier.kind(id) == TermKind::Result; });
    auto const useResultHint = hasResult && branches.hintForValue.empty();
    auto const hint = useResultHint ? branches.hintForResult : branches.hintForValue;
    _errors.report(range,
                   write.format("the branches have different types: {} and {}", branches.type, type),
                   hasUnit ? std::string { hint } : std::string {});
    _unifier.giveUp(type);
    _unifier.giveUp(branches.type);
    branches.type = _unifier.any();
}

void Inferrer::finishBranches(syntax::Expr const& expr, TermId expected, Branches const& branches)
{
    if (!branches.isExpected)
        give(expr, expected, branches.type);
}

void Inferrer::visit(syntax::Expr const& expr, syntax::If const& node, TermId expected)
{
    if (!node.otherwise)
    {
        for (auto const& branch: node.branches)
        {
            check(*branch.condition, primitive(Primitive::Bool));
            check(*branch.body, primitive(Primitive::Unit));
        }
        give(expr, expected, primitive(Primitive::Unit));
        return;
    }
    auto branches = branchesOf(expr, expected);
    for (auto const& branch: node.branches)
    {
        check(*branch.condition, primitive(Primitive::Bool));
        checkBranch(*branch.body, branches);
    }
    checkBranch(*node.otherwise, branches);
    finishBranches(expr, expected, branches);
}

void Inferrer::visit(syntax::Expr const& expr, syntax::Match const& node, TermId expected)
{
    auto const subject = infer(*node.subject);
    auto branches = branchesOf(expr, expected);
    checkArms(node.arms, subject, branches);
    finishBranches(expr, expected, branches);
}

void Inferrer::checkArms(std::span<syntax::Arm const> arms, TermId subject, Branches& branches)
{
    for (auto const& arm: arms)
    {
        // If one pattern does not fit, the others mostly do not for the same reason.
        auto const errorsBefore = _errors.count();
        bind(*arm.pattern, subject);
        if (_errors.count() > errorsBefore)
            subject = _unifier.any();
        if (arm.guard)
            check(*arm.guard, primitive(Primitive::Bool));
        checkBranch(*arm.body, branches);
    }
}

} // namespace endo::frontend
