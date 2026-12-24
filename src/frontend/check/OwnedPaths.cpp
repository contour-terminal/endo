// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <ranges>
#include <type_traits>
#include <variant>

#include <frontend/check/OwnedPaths.hpp>
#include <frontend/check/ValueParts.hpp>

namespace endo::frontend
{

namespace
{
    template <typename... Visitors>
    struct Overloaded: Visitors...
    {
        using Visitors::operator()...;
    };

    using Exprs = std::vector<syntax::Expr const*>;

    [[nodiscard]] Exprs pointersTo(std::span<syntax::ExprPtr const> all)
    {
        return all | std::views::transform(&syntax::ExprPtr::get) | std::ranges::to<Exprs>();
    }

    [[nodiscard]] Exprs valuesOf(std::span<syntax::FieldInit const> fields)
    {
        return fields | std::views::transform([](auto const& field) { return field.value.get(); })
               | std::ranges::to<Exprs>();
    }

    /// @return Whether an expression is a function that is written there, whose body runs later.
    [[nodiscard]] bool isLambda(syntax::Expr const& expr)
    {
        return std::holds_alternative<syntax::Lambda>(expr.node)
               || std::holds_alternative<syntax::PlaceholderLambda>(expr.node);
    }
} // namespace

void OwnedPaths::follow(syntax::Expr const& body)
{
    _end = through(body, OpenWithout);
}

void OwnedPaths::fail(Paths paths)
{
    if (_tries.empty())
        leave(paths);
    else
        _failed[_tries.back()] |= without(paths);
}

// {{{ Expressions

OwnedPaths::Paths OwnedPaths::through(syntax::Expr const& expr, Paths before)
{
    auto after = Paths { 0 };
    for (auto const path: { OpenWithout, FinishedWithout })
    {
        if ((before & path) == 0)
            continue;
        auto const key = std::pair { expr.id, path };
        auto known = _known.find(key);
        if (known == _known.end())
            known = _known.emplace(key, find(expr, path)).first;
        after |= known->second;
    }
    return after;
}

OwnedPaths::Paths OwnedPaths::find(syntax::Expr const& expr, Paths before)
{
    if (auto const* const callee = calleeOf(_file, expr))
        return throughCall(expr, *callee, before);
    auto const all = [&](Exprs const& parts) {
        return throughAll(parts, before, parts);
    };
    // What stands behind it, if it runs at all.
    auto const maybe = [&](Paths paths, syntax::Expr const& next) {
        return static_cast<Paths>(paths | without(through(next, paths)));
    };
    return std::visit(
        Overloaded {
            [&](syntax::Name const& /*node*/) { return throughName(expr, before); },
            [&](syntax::Field const& node) {
                // `M.x` is a name too.
                if (!_file.resolved.targets.contains(expr.id))
                    before = without(through(*node.base, before));
                return throughName(expr, before);
            },
            [&](syntax::Index const& node) {
                auto const parts = std::array<syntax::Expr const*, 2> { node.base.get(), node.index.get() };
                return throughName(expr, throughAll(parts, before, {}));
            },
            [&](syntax::Paren const& node) { return through(*node.inner, before); },
            [&](syntax::Tuple const& node) { return all(pointersTo(node.elements)); },
            [&](syntax::List const& node) { return all(pointersTo(node.elements)); },
            [&](syntax::Record const& node) { return all(valuesOf(node.fields)); },
            [&](syntax::Update const& node) {
                // What the old record holds may be replaced.
                before = without(through(*node.base, before));
                return all(valuesOf(node.fields));
            },
            [&](syntax::Unary const& node) {
                auto const after = without(through(*node.operand, before));
                if (node.op == syntax::UnaryOp::Propagate)
                    fail(after);
                return after;
            },
            [&](syntax::Binary const& node) {
                auto const parts = std::array<syntax::Expr const*, 2> { node.left.get(), node.right.get() };
                switch (node.op)
                {
                    case syntax::BinaryOp::Cons:
                    case syntax::BinaryOp::Append: return throughAll(parts, before, parts);
                    case syntax::BinaryOp::And:
                    case syntax::BinaryOp::Or:
                    case syntax::BinaryOp::Default:
                        return maybe(without(through(*node.left, before)), *node.right);
                    default: return throughAll(parts, before, {});
                }
            },
            [&](syntax::If const& node) {
                auto after = Paths { 0 };
                for (auto const& branch: node.branches)
                {
                    before = without(through(*branch.condition, before));
                    after |= through(*branch.body, before);
                }
                return static_cast<Paths>(after
                                          | (node.otherwise ? through(*node.otherwise, before) : before));
            },
            [&](syntax::Match const& node) {
                return throughArms(node.arms, without(through(*node.subject, before)));
            },
            [&](syntax::TryWith const& node) {
                _tries.push_back(&node);
                auto const after = through(*node.body, before);
                _tries.pop_back();
                return static_cast<Paths>(after | throughArms(node.arms, _failed[&node]));
            },
            [&](syntax::TryFinally const& node) {
                auto const after = through(*node.body, before);
                auto const cleaned = [&](Paths paths) {
                    return without(through(*node.cleanup, without(paths)));
                };
                auto const once = cleaned(after & (OpenWith | FinishedWith));
                auto const twice = cleaned(after & Twice);
                return static_cast<Paths>(cleaned(after & Without) | withAnother(once)
                                          | withAnother(withAnother(twice)));
            },
            [&](syntax::LetIn const& node) {
                return throughBlock(std::span { &node.definition, 1 }, node.body.get(), before);
            },
            [&](syntax::Block const& node) { return throughBlock(node.statements, nullptr, before); },
            [&](syntax::Comprehension const& node) {
                before = without(through(*node.generators.front().source, before));
                auto body = Exprs {};
                for (auto const& generator: node.generators)
                {
                    if (&generator != &node.generators.front())
                        body.push_back(generator.source.get());
                    if (generator.guard)
                        body.push_back(generator.guard.get());
                }
                body.push_back(node.body.get());
                return throughLoop(&node, nullptr, body, before);
            },
            // What they do is looked at where they are called.
            [&](syntax::Lambda const& /*node*/) { return before; },
            [&](syntax::PlaceholderLambda const& /*node*/) { return before; },
            [&](syntax::Lazy const& /*node*/) { return before; },
            [&](syntax::Seq const& /*node*/) { return before; },
            [](syntax::Unreachable const& /*node*/) { return Paths { 0 }; },
            [&](auto const& node) {
                auto parts = Exprs {};
                syntax::forEachChild(node, [&]<typename Child>(Child const& child) {
                    if constexpr (std::is_same_v<Child, syntax::Expr>)
                        parts.push_back(&child);
                });
                auto const after = throughAll(parts, before, {});
                if constexpr (std::is_same_v<std::remove_cvref_t<decltype(node)>, syntax::CommandExpr>)
                    fail(after);
                return after;
            },
        },
        expr.node);
}

OwnedPaths::Paths OwnedPaths::throughAll(std::span<syntax::Expr const* const> parts,
                                         Paths before,
                                         std::span<syntax::Expr const* const> given)
{
    auto paths = before;
    for (auto const* const part: parts)
    {
        auto const isGiven = std::ranges::contains(given, part);
        // What a path had in front of this part, it still has behind it.
        auto const from = [&](Paths had) {
            auto const after = through(*part, without(paths & had));
            return isGiven ? after : without(after);
        };
        auto const fromWithout = from(Without);
        auto const fromOnce = from(OpenWith | FinishedWith);
        auto const fromTwice = from(Twice);
        if (((fromOnce | fromTwice) & With) != 0 && !std::ranges::contains(_again, part))
            _again.push_back(part);
        paths = static_cast<Paths>(fromWithout | withAnother(fromOnce) | withAnother(withAnother(fromTwice)));
    }
    return paths;
}

OwnedPaths::Paths OwnedPaths::throughName(syntax::Expr const& name, Paths before)
{
    auto const* const local = rootLocalOf(_file, name);
    auto const known = local == nullptr ? _names.end() : _names.find(local->local);
    if (known == _names.end())
        return before;
    // Of a field or element, it is only sure if nothing else can be there.
    if (!std::holds_alternative<syntax::Name>(name.node))
    {
        auto const part = firstPartOf(name);
        if (known->second.holds != ClosedName::Holds::OnlyThis || !_tests.isKnownToHold(name.id)
            || (part && known->second.part && *part != *known->second.part))
            return before;
    }
    if ((before & FinishedWithout) != 0)
        _finishedAt.insert(name.id);
    return withAnother(before);
}

OwnedPaths::Paths OwnedPaths::throughCall(syntax::Expr const& call, syntax::Expr const& callee, Paths before)
{
    auto const given = givenIn(_file, call);
    if (caseOf(_file, callee) != nullptr)
        return throughAll(given, before, given);
    if (isExitCall(callee))
    {
        leave(throughAll(given, before, {}));
        return 0;
    }
    auto const isFinisher = [&](syntax::Expr const* argument) {
        return _tests.isClosing(*argument);
    };
    if (_tests.isClosing(callee))
    {
        auto const paths = throughAll(given, before, given);
        return without(static_cast<Paths>((paths & ~With) | finished(paths & With)));
    }
    // Nobody knows whether and how often a function calls another one.
    auto paths = throughAll(given, before, _tests.givenOnBy(call));
    if (std::ranges::any_of(given, isFinisher))
        paths |= finished(without(throughAll(given, before, given) & With));
    if (finishesInside(callee) || std::ranges::any_of(given, [&](syntax::Expr const* argument) {
            return finishesInside(*argument);
        }))
        paths |= finished(paths);
    return paths;
}

OwnedPaths::Paths OwnedPaths::throughArms(std::span<syntax::Arm const> arms, Paths before)
{
    auto after = Paths { 0 };
    for (auto const& arm: arms)
    {
        if (arm.guard)
            before |= without(through(*arm.guard, before));
        after |= through(*arm.body, before);
    }
    return after;
}

// }}}
// {{{ Statements

OwnedPaths::Paths OwnedPaths::throughBlock(std::span<syntax::StmtPtr const> statements,
                                           syntax::Expr const* last,
                                           Paths before)
{
    if (last == nullptr && !statements.empty())
        if (auto const* const value = std::get_if<syntax::ExprStmt>(&statements.back()->node))
        {
            last = value->expr.get();
            statements = statements.first(statements.size() - 1);
        }
    auto paths = before;
    auto isFinishedAtEnd = false;
    for (auto const& statement: statements)
    {
        auto const* const let = std::get_if<syntax::Let>(&statement->node);
        if (let != nullptr && let->kind == syntax::LetKind::Use)
            isFinishedAtEnd =
                isFinishedAtEnd || std::ranges::any_of(let->bindings, [&](syntax::Binding const& binding) {
                    return (through(*binding.body, paths) & With) != 0;
                });
        paths = through(*statement, paths);
    }
    if (last != nullptr)
        paths = through(*last, paths);
    return isFinishedAtEnd ? finished(paths) : paths;
}

OwnedPaths::Paths OwnedPaths::through(syntax::Stmt const& statement, Paths before)
{
    return std::visit(
        Overloaded {
            [&](syntax::ExprStmt const& node) { return without(through(*node.expr, before)); },
            [&](syntax::Let const& node) { return throughLet(node, before); },
            [&](syntax::While const& node) {
                auto const body = std::array<syntax::Expr const*, 1> { node.body.get() };
                return throughLoop(&node, node.condition.get(), body, before);
            },
            [&](syntax::For const& node) {
                auto const body = std::array<syntax::Expr const*, 1> { node.body.get() };
                return throughLoop(&node, nullptr, body, without(through(*node.source, before)));
            },
            [&](syntax::Yield const& node) { return without(through(*node.value, before)); },
            [&](auto const& node) {
                using Node = std::remove_cvref_t<decltype(node)>;
                if constexpr (std::is_same_v<Node, syntax::Break> || std::is_same_v<Node, syntax::Continue>)
                {
                    if (_loops.empty())
                        leave(before);
                    else
                        _broken[_loops.back()] |= before;
                    return Paths { 0 };
                }
                return before; // The others do nothing when the program runs.
            },
        },
        statement.node);
}

OwnedPaths::Paths OwnedPaths::throughLet(syntax::Let const& let, Paths before)
{
    for (auto const& binding: let.bindings)
    {
        auto const* body = binding.body.get();
        while (auto const* const paren = std::get_if<syntax::Paren>(&body->node))
            body = paren->inner.get();
        if (binding.parameters.empty() && !isLambda(*body))
        {
            before = without(through(*body, before));
            continue;
        }
        auto const target = _file.resolved.targets.find(binding.target->id);
        auto const* const local =
            target == _file.resolved.targets.end() ? nullptr : std::get_if<LocalRef>(&target->second);
        if (local != nullptr && isFinishedIn(*body))
            _finishers.insert(local->local);
    }
    return before;
}

OwnedPaths::Paths OwnedPaths::throughLoop(void const* loop,
                                          syntax::Expr const* head,
                                          std::span<syntax::Expr const* const> body,
                                          Paths before)
{
    _loops.push_back(loop);
    auto paths = before;
    // A round can only add paths, of which there are two.
    for ([[maybe_unused]] auto const round: std::views::iota(0, 3))
    {
        if (head != nullptr)
            paths |= without(through(*head, paths));
        paths |= throughAll(body, paths, {});
        paths |= _broken[loop];
    }
    _loops.pop_back();
    return paths;
}

// }}}
// {{{ Functions

bool OwnedPaths::isExitCall(syntax::Expr const& callee) const
{
    auto const& function = functionIn(callee);
    if (auto const member = _file.members.find(function.id); member != _file.members.end())
        return isExit(member->second.function);
    auto const target = _file.resolved.targets.find(function.id);
    return target != _file.resolved.targets.end() && isExit(target->second);
}

bool OwnedPaths::finishesInside(syntax::Expr const& function) const
{
    auto const& named = functionIn(function);
    if (isLambda(named))
        return isFinishedIn(named);
    auto const target = _file.resolved.targets.find(named.id);
    auto const* const local =
        target == _file.resolved.targets.end() ? nullptr : std::get_if<LocalRef>(&target->second);
    return local != nullptr && _finishers.contains(local->local);
}

template <typename Part>
bool OwnedPaths::isFinishedIn(Part const& part) const
{
    if constexpr (std::is_same_v<Part, syntax::Expr>)
        if (auto const* const callee = calleeOf(_file, part))
        {
            auto const isValue = [&](syntax::Expr const* argument) {
                auto const* const local = rootLocalOf(_file, *argument);
                return local != nullptr && _names.contains(local->local);
            };
            if (_tests.isClosing(*callee) && std::ranges::any_of(givenIn(_file, part), isValue))
                return true;
            if (!isLambda(functionIn(*callee)) && finishesInside(*callee))
                return true;
        }
    auto isFound = false;
    syntax::forEachChild(part, [&](auto const& child) { isFound = isFound || isFinishedIn(child); });
    return isFound;
}

// }}}

} // namespace endo::frontend
