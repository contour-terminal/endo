// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <format>
#include <functional>
#include <iterator>
#include <ranges>
#include <set>
#include <type_traits>

#include <frontend/check/Lowerer.hpp>

/// Statements and definitions inside functions.
namespace endo::frontend
{

namespace
{
    /// A `let` that takes a value apart needs one `match` for each name, so their number has a limit.
    constexpr auto MaxPartNames = std::size_t { 64 };

    /// How large a tree with copies of generic functions can be, compared with the source.
    constexpr auto MaxGrowth = std::size_t { 64 };
    constexpr auto AlwaysAllowed = std::size_t { 10'000 };

    /// @return Where a definition that is a function starts: at its first parameter.
    [[nodiscard]] SourceRange functionRange(syntax::Binding const& binding)
    {
        auto range = binding.body->range;
        if (!binding.parameters.empty())
        {
            range.line = binding.parameters.front().range.line;
            range.column = binding.parameters.front().range.column;
        }
        return range;
    }

    /// @return Whether a `break` in the body of a loop leaves it.
    [[nodiscard]] bool leavesLoop(auto const& part)
    {
        auto found = false;
        syntax::forEachChild(part, [&]<typename Node>(Node const& child) {
            if constexpr (std::is_same_v<Node, syntax::Stmt>)
            {
                if (std::holds_alternative<syntax::While>(child.node)
                    || std::holds_alternative<syntax::For>(child.node))
                    return; // It leaves only that one.
                found = found || std::holds_alternative<syntax::Break>(child.node);
            }
            found = found || leavesLoop(child);
        });
        return found;
    }
} // namespace

// {{{ Blocks

ExprId Lowerer::block(std::span<syntax::StmtPtr const> statements,
                      syntax::Expr const* last,
                      SourceRange range,
                      TypeId type,
                      Position position,
                      std::vector<typedtree::LocalCleanup> cleanup)
{
    // What leaves nothing does not count as the end of the block: the call in front of it is the last thing
    // that the block does.
    auto const isEndHidden = last == nullptr && !statements.empty() && leavesNothing(*statements.back());
    while (last == nullptr && !statements.empty() && leavesNothing(*statements.back()))
    {
        if (auto const* const let = std::get_if<syntax::Let>(&statements.back()->node))
            for (auto const& binding: let->bindings)
                leaveOut(allClausesIn(binding));
        statements = statements.first(statements.size() - 1);
    }
    if (last == nullptr && !statements.empty())
        if (auto const* const expr = std::get_if<syntax::ExprStmt>(&statements.back()->node);
            expr != nullptr && (!isEndHidden || typeOf(*expr->expr) == _unit))
        {
            last = expr->expr.get();
            statements = statements.first(statements.size() - 1);
        }

    // A call is no tail call if something is closed after it.
    auto const isUse = [&](syntax::StmtPtr const& statement) {
        auto const* const let = std::get_if<syntax::Let>(&statement->node);
        return let != nullptr
               && (let->kind == syntax::LetKind::Use
                   || std::ranges::any_of(let->bindings, [&](auto const& binding) {
                          return std::ranges::any_of(namesOf(*binding.target), [&](auto const* name) {
                              return endOf(*name).has_value();
                          });
                      }));
    };
    if (!cleanup.empty() || std::ranges::any_of(statements, isUse))
        position = Position::Inner;
    auto open = OpenBlock { .statements = {}, .groups = {}, .cleanup = std::move(cleanup) };
    for (auto const& statement: statements)
    {
        open.statements.emplace_back();
        std::visit([&](auto const& node) { local(*statement, node, open); }, statement->node);
    }
    auto const value = last == nullptr ? std::optional<ExprId> {} : lower(*last, position);

    // From the last one on, since what is needed of a definition is known when all that stands behind it is
    // lowered, copies of other definitions included.
    for (auto& group: open.groups | std::views::reverse)
        open.statements[group.place] = copiesOf(group);

    auto all = std::vector<ExprId> {};
    for (auto const& each: open.statements)
        std::ranges::copy(each, std::back_inserter(all));
    if (value)
        all.push_back(*value);
    auto const isDefinition = [&](ExprId id) {
        auto const& kind = _tree.expr(id).kind;
        return std::holds_alternative<typedtree::LetExpr>(kind)
               || std::holds_alternative<typedtree::LetRecExpr>(kind);
    };
    if (all.empty() || isDefinition(all.back()))
        all.push_back(unitAt(range));
    if (all.size() == 1 && open.cleanup.empty())
        return all.front();
    return add(typedtree::BlockExpr { std::move(open.cleanup) }, type, range, std::move(all));
}

ExprId Lowerer::closing(syntax::Expr const& expr,
                        std::vector<typedtree::LocalCleanup> cleanup,
                        Position position)
{
    if (cleanup.empty())
        return lower(expr, position);
    auto const* const statements = std::get_if<syntax::Block>(&expr.node);
    return statements == nullptr
               ? block({}, &expr, expr.range, typeOf(expr), position, std::move(cleanup))
               : block(
                     statements->statements, nullptr, expr.range, typeOf(expr), position, std::move(cleanup));
}

std::vector<typedtree::LocalCleanup> Lowerer::cleanupOf(syntax::Arm const& arm)
{
    auto const* const end = _ownership.findArm(arm.pattern->id);
    return end == nullptr ? std::vector<typedtree::LocalCleanup> {} : cleanupOf(end->finishes);
}

std::vector<typedtree::LocalCleanup> Lowerer::cleanupOf(std::span<FinishedValue const> values)
{
    auto cleanup = std::vector<typedtree::LocalCleanup> {};
    for (auto const& finished: values)
    {
        auto const local = _body.names.at(finished.names.front());
        if (auto const close = _uses.closingFunctionOf(_body.locals.at(std::to_underlying(local)).type))
            cleanup.push_back({ .local = local, .close = *close });
    }
    // The tree wants the order in which it binds them; there, `as` comes first.
    std::ranges::sort(cleanup, {}, &typedtree::LocalCleanup::local);
    return cleanup;
}

bool Lowerer::leavesNothing(syntax::Stmt const& last) const
{
    auto const* const let = std::get_if<syntax::Let>(&last.node);
    if (let == nullptr)
        return false;
    auto const all = std::span { let->bindings };
    if (let->recursion == syntax::Recursion::Recursive)
        return !variablesOf(all).empty();
    return std::ranges::all_of(std::views::iota(std::size_t { 0 }, all.size()), [&](std::size_t index) {
        return !variablesOf(all.subspan(index, 1)).empty();
    });
}

void Lowerer::local(syntax::Stmt const& statement, syntax::ExprStmt const& node, OpenBlock& block)
{
    auto const value = lower(*node.expr);
    auto const type = _tree.expr(value).type;
    if (type == _unit)
        block.add(value);
    else
        block.add(add(
            typedtree::LetExpr { .local = newLocal(type), .name = {} }, _unit, statement.range, { value }));
}

// }}}
// {{{ Definitions

void Lowerer::local(syntax::Stmt const& statement, syntax::Let const& let, OpenBlock& block)
{
    auto const all = std::span { let.bindings };
    if (let.recursion == syntax::Recursion::Recursive)
    {
        if (deferGeneric(all, statement.range, let.recursion, block))
            return;
        auto locals = std::vector<LocalId> {};
        for (auto const& binding: all)
            locals.push_back(bindDefinition(binding, false));
        block.add(letRec(all, locals, statement.range));
        return;
    }
    for (auto const index: std::views::iota(std::size_t { 0 }, all.size()))
    {
        // Each has a place of its own, for the copies.
        if (index > 0)
            block.statements.emplace_back();
        auto const range = all.size() == 1 ? statement.range : all[index].range;
        if (!deferGeneric(all.subspan(index, 1), range, let.recursion, block))
        {
            auto const& name = *all[index].target;
            auto const flag = addFlag(name, block.statements.back());
            auto const local = letValue(let, all[index], range, block);
            if (let.kind != syntax::LetKind::Use && !endOf(name))
                continue;
            if (auto const close = _uses.closingFunctionOf(_body.locals.at(std::to_underlying(local)).type))
                block.cleanup.push_back({ .local = local, .close = *close, .when = flag });
        }
    }
}

LocalId Lowerer::bindDefinition(syntax::Binding const& binding, bool isMutable)
{
    auto const local = bindName(*binding.target, isMutable);
    _body.locals.at(std::to_underlying(local)).fixedArguments = fixedArgumentsOf(binding.parameters);
    return local;
}

ExprId Lowerer::rightSide(syntax::Binding const& binding)
{
    if (!binding.parameters.empty())
        return lambda(partsOf(binding), typeOf(*binding.target), functionRange(binding));
    if (auto const* const whole = wholeLambda(binding))
        return lambda(partsOf(std::get<syntax::Lambda>(whole->node), &binding), typeOf(*whole), whole->range);
    if (!std::ranges::contains(
            binding.clauses.conditions, syntax::ClauseKind::Ensures, &syntax::Clause::kind))
        return lower(*binding.body);
    auto const value = lower(*binding.body);
    auto const type = _tree.expr(value).type;
    auto const local = newLocal(type);
    auto statements = std::vector { add(
        typedtree::LetExpr { .local = local, .name = "result" }, _unit, binding.body->range, { value }) };
    addPromises(statements, binding.clauses, local);
    statements.push_back(localAt(local, binding.body->range));
    return add(typedtree::BlockExpr {}, type, binding.body->range, std::move(statements));
}

ExprId Lowerer::assignedValue(ExprId value, syntax::Clauses const* clauses, SourceRange range)
{
    auto const isOfType = [](syntax::Clause const& clause) {
        return clause.self.has_value();
    };
    if (clauses == nullptr || std::ranges::none_of(clauses->conditions, isOfType))
        return value;
    auto const type = _tree.expr(value).type;
    auto const local = newLocal(type);
    auto statements =
        std::vector { add(typedtree::LetExpr { .local = local, .name = {} }, _unit, range, { value }) };
    auto const outside = std::exchange(_clauseResult, local);
    for (auto const& clause: clauses->conditions | std::views::filter(isOfType))
        statements.push_back(checkOf(*clause.condition, typedtree::MarkKind::Where, range));
    _clauseResult = outside;
    statements.push_back(localAt(local, range));
    return add(typedtree::BlockExpr {}, type, range, std::move(statements));
}

void Lowerer::addKnownOfVariables(std::vector<ExprId>& statements, syntax::Stmt const& loop)
{
    if (_body.variables.empty())
        return;
    auto assigned = std::set<LocalId> {};
    auto defined = std::set<LocalId> {};
    auto const look = [&]<typename Node>(this auto const& self, Node const& node) -> void {
        auto const add = [&](syntax::NodeId id, std::set<LocalId>& to) {
            if (auto const* const target = targetOf(id))
                if (auto const* const local = std::get_if<LocalRef>(target))
                    to.insert(local->local);
        };
        if constexpr (std::is_same_v<Node, syntax::Pattern>)
            add(node.id, defined);
        if constexpr (std::is_same_v<Node, syntax::Expr>)
            if (auto const* const binary = std::get_if<syntax::Binary>(&node.node);
                binary != nullptr && binary->op == syntax::BinaryOp::Assign)
                add(binary->left->id, assigned);
        syntax::forEachChild(node, self);
    };
    look(loop);
    for (auto const local: assigned)
    {
        auto const known = _body.variables.find(local);
        // The place in front of the loop does not have those that it defines itself.
        if (known == _body.variables.end() || defined.contains(local))
            continue;
        auto const outside = std::exchange(_clauseResult, _body.names.at(local));
        for (auto const& clause: known->second->conditions)
            if (clause.self && isLasting(*clause.condition))
                statements.push_back(
                    checkOf(*clause.condition, typedtree::MarkKind::Known, clause.condition->range));
        _clauseResult = outside;
    }
}

ExprId Lowerer::withKnown(ExprId value, TopLevelInfo const& info)
{
    if (!info.isMutable || info.clauses == nullptr)
        return value;
    auto const isKnown = [&](syntax::Clause const& clause) {
        return clause.self && isLasting(*clause.condition);
    };
    if (std::ranges::none_of(info.clauses->conditions, isKnown))
        return value;
    auto const type = _tree.expr(value).type;
    auto const range = _tree.expr(value).range;
    auto const local = newLocal(type);
    auto statements =
        std::vector { add(typedtree::LetExpr { .local = local, .name = {} }, _unit, range, { value }) };
    auto const outside = std::exchange(_clauseResult, local);
    for (auto const& clause: info.clauses->conditions | std::views::filter(isKnown))
        statements.push_back(checkOf(*clause.condition, typedtree::MarkKind::Known, range));
    _clauseResult = outside;
    statements.push_back(localAt(local, range));
    return add(typedtree::BlockExpr {}, type, range, std::move(statements));
}

bool Lowerer::isLasting(syntax::Expr const& condition) const
{
    auto const* const target = targetOf(condition.id);
    if (auto const* const local = target == nullptr ? nullptr : std::get_if<LocalRef>(target))
        if (auto const known = _body.names.find(local->local);
            known != _body.names.end() && _body.locals.at(std::to_underlying(known->second)).isMutable)
            return false;
    if (auto const* const top = target == nullptr ? nullptr : std::get_if<TopLevelRef>(target);
        top != nullptr && _topLevel.at(std::to_underlying(top->binding)).isMutable)
        return false;
    auto isSo = true;
    syntax::forEachChild(condition, [&]<typename Node>(Node const& child) {
        if constexpr (std::is_same_v<Node, syntax::Expr>)
            isSo = isSo && isLasting(child);
        else if constexpr (std::is_same_v<Node, syntax::Stmt>)
            isSo = false; // Such a condition is rare enough.
    });
    return isSo;
}

LocalId Lowerer::letValue(syntax::Let const& let,
                          syntax::Binding const& binding,
                          SourceRange range,
                          OpenBlock& block)
{
    auto const isMutable = let.kind == syntax::LetKind::Mutable;
    auto const* const name = std::get_if<syntax::NamePattern>(&binding.target->node);
    if (name == nullptr)
    {
        return letParts(let, binding, range, block);
    }
    auto const value = rightSide(binding);
    auto const local = bindDefinition(binding, isMutable);
    if (isMutable && !binding.clauses.conditions.empty())
        _body.variables.insert_or_assign(std::get<LocalRef>(*targetOf(binding.target->id)).local,
                                         &binding.clauses);
    block.add(add(typedtree::LetExpr { .local = local, .name = name->name, .isMutable = isMutable },
                  _unit,
                  range,
                  { value }));
    return local;
}

LocalId Lowerer::letParts(syntax::Let const& let,
                          syntax::Binding const& binding,
                          SourceRange range,
                          OpenBlock& block)
{
    auto const value = rightSide(binding);
    auto const whole = newLocal(_tree.expr(value).type);
    block.add(add(typedtree::LetExpr { .local = whole, .name = {} }, _unit, range, { value }));

    auto const found = namesOf(*binding.target);
    if (found.size() > MaxPartNames)
    {
        notSupported(binding.target->range, not_lowered::LargePatterns);
        return whole;
    }
    auto const isMutable = let.kind == syntax::LetKind::Mutable;
    for (auto const* const name: found)
    {
        auto const flag = addFlag(*name, block.statements.back());
        auto const& text = std::get<syntax::NamePattern>(name->node).name;
        auto names = PatternNames { .areCopies = true, .only = text, .copies = {}, .locals = {} };
        auto const parts = pattern(*binding.target, names);
        auto const part = localAt(names.copies.front().second, name->range);
        auto const content = withKnown(
            takeApart(localAt(whole, binding.target->range), parts, part, binding.target->range), name->id);
        block.add(add(
            typedtree::LetExpr { .local = bindName(*name, isMutable), .name = text, .isMutable = isMutable },
            _unit,
            name->range,
            { content }));
        if (endOf(*name))
            if (auto const close = _uses.closingFunctionOf(_body.locals.back().type))
                block.cleanup.push_back({ .local = LocalId { static_cast<uint32_t>(_body.locals.size() - 1) },
                                          .close = *close,
                                          .when = flag });
    }
    return whole;
}

ExprId Lowerer::letRec(std::span<syntax::Binding const> bindings,
                       std::span<LocalId const> locals,
                       SourceRange range)
{
    auto names = std::vector<typedtree::RecName> {};
    auto lambdas = std::vector<ExprId> {};
    for (auto const& [binding, local]: std::views::zip(bindings, locals))
    {
        auto const* const name = std::get_if<syntax::NamePattern>(&binding.target->node);
        names.push_back({ .local = local, .name = name == nullptr ? std::string {} : name->name });
        lambdas.push_back(rightSide(binding));
        if (!std::holds_alternative<typedtree::LambdaExpr>(_tree.expr(lambdas.back()).kind))
            notSupported(binding.range, not_lowered::RecursiveValues);
    }
    return add(typedtree::LetRecExpr { std::move(names) }, _unit, range, std::move(lambdas));
}

// }}}
// {{{ Copies of generic definitions

std::set<uint32_t> Lowerer::variablesOf(std::span<syntax::Binding const> bindings) const
{
    auto variables = std::set<uint32_t> {};
    for (auto const& binding: bindings)
        if (auto const known = _file.generics.find(binding.target->id); known != _file.generics.end())
            variables.insert(known->second.variables.begin(), known->second.variables.end());
    return variables;
}

bool Lowerer::deferGeneric(std::span<syntax::Binding const> bindings,
                           SourceRange range,
                           syntax::Recursion recursion,
                           OpenBlock& block)
{
    auto const variables = variablesOf(bindings);
    if (variables.empty())
        return false;

    auto& group =
        block.groups.emplace_back(GenericGroup { .bindings = bindings,
                                                 .range = range,
                                                 .recursion = recursion,
                                                 .variables = { variables.begin(), variables.end() },
                                                 .first = {},
                                                 .copies = {},
                                                 .numbers = {},
                                                 .current = {},
                                                 .frame = _body.frames.size() - 1,
                                                 .place = block.statements.size() - 1 });
    for (auto const index: std::views::iota(std::size_t { 0 }, bindings.size()))
    {
        auto const* const target = targetOf(bindings[index].target->id);
        if (target == nullptr || !std::holds_alternative<LocalRef>(*target))
            continue;
        auto name = GenericName { .group = &group, .index = index, .positions = {} };
        if (auto const known = _file.generics.find(bindings[index].target->id); known != _file.generics.end())
            for (auto const variable: known->second.variables)
                name.positions.push_back(static_cast<std::size_t>(std::ranges::distance(
                    group.variables.begin(), std::ranges::lower_bound(group.variables, variable))));
        _body.generics.insert_or_assign(std::get<LocalRef>(*target).local, std::move(name));
    }
    std::ranges::copy(std::views::iota(std::size_t { 0 }, group.variables.size()),
                      std::back_inserter(group.first));
    if (bindings.size() > 1)
        relateVariables(group);
    return true;
}

void Lowerer::relateVariables(GenericGroup& group) const
{
    auto const placeOf = [&](uint32_t variable) {
        return static_cast<std::size_t>(std::ranges::distance(
            group.variables.begin(), std::ranges::lower_bound(group.variables, variable)));
    };
    auto const relate = [&](syntax::Expr const& use) {
        auto const* const target = targetOf(use.id);
        auto const* const local = target == nullptr ? nullptr : std::get_if<LocalRef>(target);
        auto const name = local == nullptr ? _body.generics.end() : _body.generics.find(local->local);
        auto const arguments = _file.typeArguments.find(use.id);
        if (name == _body.generics.end() || name->second.group != &group
            || arguments == _file.typeArguments.end())
            return;
        for (auto const& [position, argument]: std::views::zip(name->second.positions, arguments->second))
        {
            auto const* const variable = typeAs<typedtree::TypeVariable>(argument);
            if (variable == nullptr || !std::ranges::contains(group.variables, variable->index))
                continue;
            auto const inside = group.first[placeOf(variable->index)];
            auto const used = group.first[position];
            std::ranges::replace(group.first, std::max(inside, used), std::min(inside, used));
        }
    };
    auto const walk = [&](this auto const& self, auto const& node) -> void {
        if constexpr (std::is_same_v<std::remove_cvref_t<decltype(node)>, syntax::Expr>)
            if (std::holds_alternative<syntax::Name>(node.node))
                relate(node);
        syntax::forEachChild(node, self);
    };
    for (auto const& binding: group.bindings)
        walk(*binding.body);
}

std::optional<LocalId> Lowerer::copyFor(syntax::Expr const& use, GenericName const& name)
{
    auto& group = *name.group;
    // Inside a `let rec`, its names have the types of the copy that is being lowered.
    if (group.current)
        return group.copies[*group.current].locals[name.index];

    // A variable that this definition does not mention can stand for any type; this one meets every limit.
    auto arguments = std::vector(group.variables.size(), primitive(typedtree::Primitive::I64));
    for (auto const& [position, argument]: std::views::zip(name.positions, typeArgumentsOf(use.id)))
        for (auto const index: std::views::iota(std::size_t { 0 }, arguments.size()))
            if (group.first[index] == group.first[position])
                arguments[index] = argument;

    auto const known = group.numbers.find(arguments);
    if (known != group.numbers.end())
        return group.copies[known->second].locals[name.index];
    if (_exprCount > (MaxGrowth * _file.resolved.file.nodeCount) + AlwaysAllowed)
    {
        notSupported(use.range, not_lowered::Copies);
        return std::nullopt;
    }

    // The locals belong to the block of the definition, and their types are those of this copy.
    auto copy = GenericGroup::Copy { .arguments = arguments, .locals = {} };
    auto outside = enterCopy(group, arguments);
    for (auto const& binding: group.bindings)
    {
        copy.locals.push_back(newLocal(typeOf(*binding.target)));
        auto& local = _body.locals.back();
        local.frame = group.frame;
        local.fixedArguments = fixedArgumentsOf(binding.parameters);
    }
    leaveCopy(std::move(outside));
    auto const result = copy.locals[name.index];
    group.numbers.emplace(std::move(arguments), group.copies.size());
    group.copies.push_back(std::move(copy));
    return result;
}

Lowerer::Replacement Lowerer::enterCopy(GenericGroup const& group, std::span<TypeId const> arguments)
{
    auto variables = _body.replacement.variables;
    for (auto const& [variable, argument]: std::views::zip(group.variables, arguments))
        variables.insert_or_assign(variable, argument);
    return std::exchange(_body.replacement, Replacement { .variables = std::move(variables), .types = {} });
}

std::vector<ExprId> Lowerer::copiesOf(GenericGroup& group)
{
    auto statements = std::vector<ExprId> {};
    // Without a copy the tree has nothing of it, so its clauses are listed around it.
    if (group.copies.empty())
        for (auto const& binding: group.bindings)
            leaveOut(allClausesIn(binding));
    for (auto const index: std::views::iota(std::size_t { 0 }, group.copies.size()))
    {
        auto const& copy = group.copies[index];
        group.current = index;
        auto outside = enterCopy(group, copy.arguments);
        if (group.recursion == syntax::Recursion::Recursive)
        {
            statements.push_back(letRec(group.bindings, copy.locals, group.range));
        }
        else
        {
            auto const& binding = group.bindings.front();
            auto const value = rightSide(binding);
            statements.push_back(
                add(typedtree::LetExpr { .local = copy.locals.front(),
                                         .name = std::get<syntax::NamePattern>(binding.target->node).name },
                    _unit,
                    group.range,
                    { value }));
        }
        leaveCopy(std::move(outside));
    }
    group.current.reset();
    return statements;
}

// }}}
// {{{ Other statements

ExprId Lowerer::statement(syntax::Stmt const& statement, syntax::While const& loop)
{
    // An `invariant` holds in front of each round and behind the last one, so whenever the condition is
    // looked at.
    auto checks = std::vector<ExprId> {};
    addChecks(checks, loop.clauses, syntax::ClauseKind::Invariant);
    addMeasures(checks, loop.clauses);
    addKnownOfVariables(checks, statement);
    auto condition = lower(*loop.condition);
    if (!checks.empty())
    {
        checks.push_back(condition);
        condition =
            add(typedtree::BlockExpr {}, typeOf(*loop.condition), loop.condition->range, std::move(checks));
    }
    auto const body = lower(*loop.body);
    auto all = std::vector { add(typedtree::WhileExpr {}, _unit, statement.range, { condition, body }) };
    // A `break` does not look at the condition of the loop.
    if (leavesLoop(*loop.body))
        addKnownOfVariables(all, statement);
    return all.size() == 1 ? all.front()
                           : add(typedtree::BlockExpr {}, _unit, statement.range, std::move(all));
}

ExprId Lowerer::statement(syntax::Stmt const& statement, syntax::For const& loop)
{
    auto const whole =
        loopOver({ .pattern = *loop.pattern, .source = *loop.source, .bodyRange = loop.body->range },
                 statement.range,
                 [&] { return roundOf(statement, loop); });
    auto all = std::vector { whole };
    addChecksBehind(all, loop);
    addKnownOfVariables(all, statement);
    return all.size() == 1 ? whole : add(typedtree::BlockExpr {}, _unit, statement.range, std::move(all));
}

void Lowerer::addChecksBehind(std::vector<ExprId>& statements, syntax::For const& loop)
{
    // Behind a `break` it need not hold.
    if (leavesLoop(*loop.body))
        return;
    auto elements = std::set<Target> {};
    for (auto const* const name: namesOf(*loop.pattern))
        if (auto const* const target = targetOf(name->id))
            elements.insert(*target);
    auto const namesElement = [&](this auto const& self, syntax::Expr const& expr) -> bool {
        auto const* const target = targetOf(expr.id);
        auto found = target != nullptr && elements.contains(*target);
        syntax::forEachChild(expr, [&]<typename Node>(Node const& child) {
            if constexpr (std::is_same_v<Node, syntax::Expr>)
                found = found || self(child);
            else if constexpr (std::is_same_v<Node, syntax::Stmt>)
                found = true; // Such a condition is rare enough.
        });
        return found;
    };
    for (auto const& clause: loop.clauses.conditions)
        if (clause.kind == syntax::ClauseKind::Invariant && !namesElement(*clause.condition))
            statements.push_back(checkOf(*clause.condition, typedtree::MarkKind::Invariant, clause.range));
}

ExprId Lowerer::roundOf(syntax::Stmt const& statement, syntax::For const& loop)
{
    auto const finished = _ownership.loops.find(loop.pattern->id);
    if (finished == _ownership.loops.end())
        return checkedRound(statement, loop);
    // In the tree, a block closes only what it binds itself.
    auto children = std::vector<ExprId> {};
    auto cleanup = std::vector<typedtree::LocalCleanup> {};
    for (auto const& [element, close, when]: cleanupOf(finished->second))
    {
        auto const value = localAt(element, loop.pattern->range);
        auto const local = newLocal(_tree.expr(value).type);
        children.push_back(
            add(typedtree::LetExpr { .local = local, .name = {} }, _unit, loop.pattern->range, { value }));
        cleanup.push_back({ .local = local, .close = close });
    }
    children.push_back(checkedRound(statement, loop));
    return add(typedtree::BlockExpr { std::move(cleanup) }, _unit, loop.body->range, std::move(children));
}

ExprId Lowerer::checkedRound(syntax::Stmt const& statement, syntax::For const& loop)
{
    // Its `invariant` can name the element, so it holds in front of each round.
    auto statements = std::vector<ExprId> {};
    addKnown(statements, *loop.pattern);
    addChecks(statements, loop.clauses, syntax::ClauseKind::Invariant);
    addKnownOfVariables(statements, statement);
    auto const body = lower(*loop.body);
    if (statements.empty())
        return body;
    statements.push_back(body);
    return add(typedtree::BlockExpr {}, _unit, loop.body->range, std::move(statements));
}

ExprId Lowerer::loopOver(LoopHead const& head, SourceRange place, std::function<ExprId()> const& lowerBody)
{
    auto const withoutParentheses = [](syntax::Expr const* expr) {
        while (auto const* const paren = std::get_if<syntax::Paren>(&expr->node))
            expr = paren->inner.get();
        return expr;
    };
    auto const* source = withoutParentheses(&head.source);

    // A range of numbers is counted, without a list, also if it is written as one: `[1..n]`.
    auto const* const list = std::get_if<syntax::List>(&source->node);
    auto const* const only =
        list != nullptr && list->elements.size() == 1 ? list->elements.front().get() : source;
    auto const* const range = std::get_if<syntax::Range>(&only->node);
    auto const isCounted = range != nullptr && !isText(typeOf(*range->first));
    auto children = std::vector<ExprId> {};
    if (isCounted)
    {
        children.push_back(lower(*range->first));
        children.push_back(range->step
                               ? lower(*range->step)
                               : add(typedtree::IntExpr { "1" }, typeOf(*range->first), source->range));
        children.push_back(lower(*range->last));
    }
    else
    {
        children.push_back(lower(*source));
    }

    auto const& target = head.pattern;
    auto const* const name = std::get_if<syntax::NamePattern>(&target.node);
    auto const local = name == nullptr ? newLocal(typeOf(target)) : bindName(target);
    auto const parts = name == nullptr && hasNames(target) ? std::optional { pattern(target) } : std::nullopt;
    auto body = lowerBody();
    if (parts)
        body = takeApart(localAt(local, target.range), *parts, body, head.bodyRange);
    children.push_back(body);

    auto const text = name == nullptr ? std::string {} : name->name;
    auto const isSequence = typeAs<typedtree::SeqType>(_tree.expr(children.front()).type) != nullptr;
    auto const kind = [&]() -> typedtree::ExprKind {
        if (isCounted)
            return typedtree::ForRangeExpr { .local = local, .name = text };
        if (isSequence)
            return typedtree::ForSeqExpr { .local = local, .name = text };
        return typedtree::ForListExpr { .local = local, .name = text };
    };
    return add(kind(), _unit, place, std::move(children));
}

ExprId Lowerer::statement(syntax::Stmt const& statement, syntax::Break const& /*node*/)
{
    return add(typedtree::BreakExpr {}, _unit, statement.range);
}

ExprId Lowerer::statement(syntax::Stmt const& statement, syntax::Continue const& /*node*/)
{
    return add(typedtree::ContinueExpr {}, _unit, statement.range);
}

std::nullopt_t Lowerer::statement(syntax::Stmt const& /*statement*/, syntax::ImportStmt const& /*node*/)
{
    return std::nullopt; // See useModule().
}

std::nullopt_t Lowerer::statement(syntax::Stmt const& /*statement*/, syntax::OpenStmt const& /*node*/)
{
    return std::nullopt;
}

ExprId Lowerer::statement(syntax::Stmt const& statement, syntax::Assert const& node)
{
    return checkOf(*node.condition, typedtree::MarkKind::Assert, statement.range);
}

ExprId Lowerer::statement(syntax::Stmt const& statement, syntax::Assume const& node)
{
    return checkOf(*node.condition, typedtree::MarkKind::Assume, statement.range);
}

std::nullopt_t Lowerer::statement(syntax::Stmt const& /*statement*/, syntax::TypeDecl const& /*type*/)
{
    return std::nullopt; // See declareType().
}

std::nullopt_t Lowerer::statement(syntax::Stmt const& /*statement*/, syntax::ModuleDecl const& /*node*/)
{
    return std::nullopt; // The resolver reports one inside a function.
}

std::nullopt_t Lowerer::statement(syntax::Stmt const& /*statement*/, syntax::ErrorStmt const& /*node*/)
{
    return std::nullopt;
}

// }}}

} // namespace endo::frontend
