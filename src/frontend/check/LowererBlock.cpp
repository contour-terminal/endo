// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <iterator>
#include <ranges>

#include <frontend/check/Lowerer.hpp>
#include <frontend/syntax/LostNames.hpp>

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
} // namespace

// {{{ Blocks

ExprId Lowerer::block(std::span<syntax::StmtPtr const> statements,
                      syntax::Expr const* last,
                      SourceRange range,
                      TypeId type,
                      Position position)
{
    if (last == nullptr && !statements.empty())
        if (auto const* const expr = std::get_if<syntax::ExprStmt>(&statements.back()->node))
        {
            last = expr->expr.get();
            statements = statements.first(statements.size() - 1);
        }

    auto open = OpenBlock {};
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
    if (all.size() == 1)
        return all.front();
    return add(typedtree::BlockExpr {}, type, range, std::move(all));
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
    if (let.kind == syntax::LetKind::Use)
    {
        notSupported(statement.range, not_lowered::Use);
        return;
    }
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
            letValue(let, all[index], range, block);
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
        return lambda(binding.parameters,
                      *binding.body,
                      typeOf(binding.target->id),
                      functionRange(binding),
                      &binding.clauses,
                      binding.type);
    leaveOutCondition(binding.type);
    return lower(*binding.body);
}

void Lowerer::letValue(syntax::Let const& let,
                       syntax::Binding const& binding,
                       SourceRange range,
                       OpenBlock& block)
{
    auto const isMutable = let.kind == syntax::LetKind::Mutable;
    auto const* const name = std::get_if<syntax::NamePattern>(&binding.target->node);
    if (name == nullptr)
    {
        letParts(let, binding, range, block);
        return;
    }
    auto const value = rightSide(binding);
    auto const local = bindDefinition(binding, isMutable);
    block.add(add(typedtree::LetExpr { .local = local, .name = name->name, .isMutable = isMutable },
                  _unit,
                  range,
                  { value }));
}

void Lowerer::letParts(syntax::Let const& let,
                       syntax::Binding const& binding,
                       SourceRange range,
                       OpenBlock& block)
{
    auto const value = rightSide(binding);
    auto const whole = newLocal(_tree.expr(value).type);
    block.add(add(typedtree::LetExpr { .local = whole, .name = {} }, _unit, range, { value }));

    auto found = std::vector<syntax::Pattern const*> {};
    syntax::forEachName(*binding.target, [&](syntax::Pattern const& name) { found.push_back(&name); });
    if (found.size() > MaxPartNames)
    {
        notSupported(binding.target->range, not_lowered::LargePatterns);
        return;
    }
    if (found.empty() && hasNames(*binding.target))
        std::ignore = pattern(*binding.target); // It reports what is not supported.
    auto const isMutable = let.kind == syntax::LetKind::Mutable;
    for (auto const* const name: found)
    {
        auto names = PatternNames { .areCopies = true, .only = name->id, .copies = {} };
        auto const parts = pattern(*binding.target, names);
        if (names.copies.empty())
            return; // The pattern is not supported.
        auto const part = localAt(names.copies.front().second, name->range);
        auto const content =
            takeApart(localAt(whole, binding.target->range), parts, part, binding.target->range);
        block.add(add(typedtree::LetExpr { .local = bindName(*name, isMutable),
                                           .name = std::get<syntax::NamePattern>(name->node).name,
                                           .isMutable = isMutable },
                      _unit,
                      name->range,
                      { content }));
    }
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

bool Lowerer::deferGeneric(std::span<syntax::Binding const> bindings,
                           SourceRange range,
                           syntax::Recursion recursion,
                           OpenBlock& block)
{
    auto variables = std::set<uint32_t> {};
    for (auto const& binding: bindings)
        if (auto const known = _file.generics.find(binding.target->id); known != _file.generics.end())
            variables.insert(known->second.variables.begin(), known->second.variables.end());
    if (variables.empty())
        return false;

    auto& group =
        block.groups.emplace_back(GenericGroup { .bindings = bindings,
                                                 .range = range,
                                                 .recursion = recursion,
                                                 .variables = { variables.begin(), variables.end() },
                                                 .copies = {},
                                                 .numbers = {},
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
    return true;
}

std::optional<LocalId> Lowerer::copyFor(syntax::Expr const& use, GenericName const& name)
{
    auto& group = *name.group;
    // A variable that this definition does not mention can stand for any type; this one meets every limit.
    auto arguments = std::vector(group.variables.size(), primitive(typedtree::Primitive::I64));
    for (auto const& [position, argument]: std::views::zip(name.positions, typeArgumentsOf(use.id)))
        arguments[position] = argument;

    auto const known = group.numbers.find(arguments);
    if (known != group.numbers.end())
        return group.copies[known->second].locals[name.index];
    if (_exprCount > MaxGrowth * _file.resolved.file.nodeCount + AlwaysAllowed)
    {
        notSupported(use.range, not_lowered::Copies);
        return std::nullopt;
    }

    // The locals belong to the block of the definition, and their types are those of this copy.
    auto copy = GenericGroup::Copy { .arguments = arguments, .locals = {} };
    auto outside = enterCopy(group, arguments);
    for (auto const& binding: group.bindings)
    {
        copy.locals.push_back(newLocal(typeOf(binding.target->id)));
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
    auto next = std::size_t { 0 };
    // Lowering one can ask for more of a `let rec`.
    while (next < group.copies.size())
    {
        auto const copy = group.copies[next++];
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
    // One that another needs was asked for later, and has to stand in front of it.
    if (group.recursion == syntax::Recursion::Recursive)
        std::ranges::reverse(statements);
    return statements;
}

// }}}
// {{{ Other statements

ExprId Lowerer::statement(syntax::Stmt const& statement, syntax::While const& loop)
{
    leaveOut(loop.clauses);
    auto const condition = lower(*loop.condition);
    auto const body = lower(*loop.body);
    return add(typedtree::WhileExpr {}, _unit, statement.range, { condition, body });
}

ExprId Lowerer::statement(syntax::Stmt const& statement, syntax::For const& loop)
{
    leaveOut(loop.clauses);
    auto const* source = loop.source.get();
    while (auto const* const paren = std::get_if<syntax::Paren>(&source->node))
        source = paren->inner.get();

    // A range of numbers is counted, without a list.
    auto const* const range = std::get_if<syntax::Range>(&source->node);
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

    auto const& target = *loop.pattern;
    auto const* const name = std::get_if<syntax::NamePattern>(&target.node);
    auto const local = name == nullptr ? newLocal(typeOf(target.id)) : bindName(target);
    auto const parts = name == nullptr && hasNames(target) ? std::optional { pattern(target) } : std::nullopt;
    auto body = lower(*loop.body);
    if (parts)
        body = takeApart(localAt(local, target.range), *parts, body, loop.body->range);
    children.push_back(body);

    auto const text = name == nullptr ? std::string {} : name->name;
    auto const isSequence = typeAs<typedtree::SeqType>(_tree.expr(children.front()).type) != nullptr;
    auto kind = isCounted ? typedtree::ExprKind { typedtree::ForRangeExpr { .local = local, .name = text } }
                : isSequence
                    ? typedtree::ExprKind { typedtree::ForSeqExpr { .local = local, .name = text } }
                    : typedtree::ExprKind { typedtree::ForListExpr { .local = local, .name = text } };
    return add(std::move(kind), _unit, statement.range, std::move(children));
}

ExprId Lowerer::statement(syntax::Stmt const& statement, syntax::Break const& /*node*/)
{
    return add(typedtree::BreakExpr {}, _unit, statement.range);
}

ExprId Lowerer::statement(syntax::Stmt const& statement, syntax::Continue const& /*node*/)
{
    return add(typedtree::ContinueExpr {}, _unit, statement.range);
}

std::nullopt_t Lowerer::statement(syntax::Stmt const& /*statement*/, syntax::OpenStmt const& /*node*/)
{
    return std::nullopt;
}

std::nullopt_t Lowerer::statement(syntax::Stmt const& /*statement*/, syntax::Assert const& /*node*/)
{
    leaveOut(typedtree::ClauseKind::Assert);
    return std::nullopt;
}

std::nullopt_t Lowerer::statement(syntax::Stmt const& /*statement*/, syntax::Assume const& /*node*/)
{
    leaveOut(typedtree::ClauseKind::Assume);
    return std::nullopt;
}

std::nullopt_t Lowerer::statement(syntax::Stmt const& statement, syntax::TypeDecl const& type)
{
    std::visit(
        [&]<typename Definition>(Definition const& /*definition*/) {
            // Another name for a type leaves nothing: the types of the file do not mention it.
            if constexpr (NotLowered<Definition>)
                notSupported(statement.range, NotLoweredName<Definition>);
        },
        type.definition);
    return std::nullopt;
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
