// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <functional>
#include <ranges>
#include <span>
#include <utility>
#include <variant>

#include <frontend/check/ValueParts.hpp>

namespace endo::frontend
{

namespace
{
    /// The operators whose value has the operands in it, or is one of them.
    constexpr auto PassingOperators =
        std::array { syntax::BinaryOp::Default, syntax::BinaryOp::Cons, syntax::BinaryOp::Append };

    template <typename... Visitors>
    struct Overloaded: Visitors...
    {
        using Visitors::operator()...;
    };
} // namespace

CaseRef const* caseOf(TypedFile const& file, syntax::Expr const& function)
{
    auto const* source = &function;
    while (auto const* const paren = std::get_if<syntax::Paren>(&source->node))
        source = paren->inner.get();
    auto const target = file.resolved.targets.find(source->id);
    return target == file.resolved.targets.end() ? nullptr : std::get_if<CaseRef>(&target->second);
}

std::optional<std::set<typedtree::LocalId>> namesBuiltInto(TypedFile const& file, syntax::Expr const& expr)
{
    auto names = std::set<typedtree::LocalId> {};
    auto left = std::vector { &expr };
    while (!left.empty())
    {
        auto const& next = *left.back();
        left.pop_back();
        auto const ofCall = [&](syntax::Expr const& function) {
            if (caseOf(file, function) == nullptr)
                return false;
            left.append_range(givenIn(file, next));
            return true;
        };
        auto const ofParts = [&](auto const& /*node*/) {
            left.append_range(valuesIn(file, next, CallResult::New));
            return true;
        };
        auto const isBuilt = std::visit(
            Overloaded {
                [&](syntax::Name const& /*node*/) {
                    auto const target = file.resolved.targets.find(next.id);
                    if (target != file.resolved.targets.end())
                        if (auto const* const local = std::get_if<LocalRef>(&target->second))
                            names.insert(local->local);
                    return true;
                },
                [](syntax::NumberLit const& /*node*/) { return true; },
                [](syntax::StringLit const& /*node*/) { return true; },
                [](syntax::BoolLit const& /*node*/) { return true; },
                [](syntax::UnitLit const& /*node*/) { return true; },
                [&](syntax::Field const& node) {
                    // One part of what a name has; the name itself is not given on.
                    return std::holds_alternative<syntax::Name>(node.base->node)
                           && !file.members.contains(next.id);
                },
                [&](syntax::Paren const& node) { return ofParts(node); },
                [&](syntax::Tuple const& node) { return ofParts(node); },
                [&](syntax::List const& node) { return ofParts(node); },
                [&](syntax::Record const& node) { return ofParts(node); },
                [&](syntax::Call const& node) { return ofCall(*node.callee); },
                [&](syntax::Binary const& node) {
                    return node.op == syntax::BinaryOp::Pipe && ofCall(*node.right);
                },
                [&](syntax::Block const& node) { return node.statements.size() == 1 && ofParts(node); },
                [](auto const& /*node*/) { return false; },
            },
            next.node);
        if (!isBuilt)
            return std::nullopt;
    }
    return names;
}

std::vector<syntax::Expr const*> givenIn(TypedFile const& file, syntax::Expr const& call)
{
    auto arguments = std::vector<syntax::Expr const*> {};
    // The calls and functions that are left. A function can have some of its arguments already.
    auto left = std::vector { &call };
    auto const add = [&](syntax::Expr const& argument) {
        // It stands for another argument, which is found where it is given.
        if (!std::holds_alternative<syntax::Placeholder>(argument.node))
            arguments.push_back(&argument);
    };
    while (!left.empty())
    {
        auto const& next = *left.back();
        left.pop_back();
        std::visit(Overloaded {
                       [&](syntax::Paren const& node) { left.push_back(node.inner.get()); },
                       [&](syntax::PlaceholderLambda const& node) { left.push_back(node.body.get()); },
                       [&](syntax::Call const& node) {
                           left.push_back(node.callee.get());
                           for (auto const& argument: node.arguments)
                               add(*argument);
                       },
                       [&](syntax::Field const& node) {
                           if (file.members.contains(next.id))
                               add(*node.base);
                       },
                       [&](syntax::Binary const& node) {
                           if (node.op == syntax::BinaryOp::Pipe)
                               add(*node.left);
                           else if (node.op == syntax::BinaryOp::ComposeForward
                                    || node.op == syntax::BinaryOp::ComposeBackward)
                               left.push_back(node.left.get());
                           else
                               return;
                           left.push_back(node.right.get());
                       },
                       [](auto const& /*node*/) {},
                   },
                   next.node);
    }
    return arguments;
}

std::vector<syntax::Expr const*> valuesIn(TypedFile const& file, syntax::Expr const& expr, CallResult result)
{
    using Values = std::vector<syntax::Expr const*>;
    auto const pointersTo = [](std::span<syntax::ExprPtr const> all) {
        return all | std::views::transform(&syntax::ExprPtr::get) | std::ranges::to<Values>();
    };
    auto const add = [](Values values, auto const& rows, auto part) {
        for (auto const& row: rows)
            values.push_back(std::invoke(part, row).get());
        return values;
    };
    auto const ofCall = [&](syntax::Expr const& function) {
        return result == CallResult::MayBeArgument || caseOf(file, function) != nullptr ? givenIn(file, expr)
                                                                                        : Values {};
    };
    return std::visit(
        Overloaded {
            [&](syntax::Paren const& node) { return Values { node.inner.get() }; },
            [&](syntax::Tuple const& node) { return pointersTo(node.elements); },
            [&](syntax::List const& node) { return pointersTo(node.elements); },
            [&](syntax::Comprehension const& node) {
                return add(
                    {}, node.generators, &syntax::Generator::source); // Its body uses names of its own.
            },
            [&](syntax::Record const& node) { return add({}, node.fields, &syntax::FieldInit::value); },
            [&](syntax::Update const& node) {
                return add({ node.base.get() }, node.fields, &syntax::FieldInit::value);
            },
            [&](syntax::Call const& node) { return ofCall(*node.callee); },
            [&](syntax::Lazy const& node) { return Values { node.body.get() }; },
            [&](syntax::Index const& node) { return Values { node.base.get() }; },
            [&](syntax::Field const& node) {
                // A part, or the argument of a function behind the dot; `M.x` has neither.
                auto const isCall = file.members.contains(expr.id);
                return file.resolved.targets.contains(expr.id) || (isCall && result == CallResult::New)
                           ? Values {}
                           : Values { node.base.get() };
            },
            [&](syntax::Unary const& node) {
                return node.op == syntax::UnaryOp::Propagate ? Values { node.operand.get() } : Values {};
            },
            [&](syntax::Binary const& node) {
                if (node.op == syntax::BinaryOp::Pipe)
                    return ofCall(*node.right);
                return std::ranges::contains(PassingOperators, node.op)
                           ? Values { node.left.get(), node.right.get() }
                           : Values {};
            },
            [&](syntax::If const& node) {
                auto values = add({}, node.branches, &syntax::Branch::body);
                if (node.otherwise)
                    values.push_back(node.otherwise.get());
                return values;
            },
            [&](syntax::Match const& node) { return add({}, node.arms, &syntax::Arm::body); },
            [&](syntax::TryWith const& node) {
                return add({ node.body.get() }, node.arms, &syntax::Arm::body);
            },
            [&](syntax::TryFinally const& node) { return Values { node.body.get() }; },
            [&](syntax::LetIn const& node) { return Values { node.body.get() }; },
            [&](syntax::Block const& node) {
                auto const* const last = node.statements.empty()
                                             ? nullptr
                                             : std::get_if<syntax::ExprStmt>(&node.statements.back()->node);
                return last == nullptr ? Values {} : Values { last->expr.get() };
            },
            [](auto const& /*node*/) { return Values {}; },
        },
        expr.node);
}

} // namespace endo::frontend
