// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <format>
#include <ranges>
#include <utility>
#include <variant>

#include <frontend/check/Lowerer.hpp>
#include <frontend/check/Lowering.hpp>
#include <frontend/syntax/Table.hpp>

/// Functions and patterns.
namespace endo::frontend
{

std::optional<uint32_t> Lowerer::fixedArgumentsOf(std::span<syntax::Parameter const> parameters)
{
    if (parameters.empty() || parameters.back().kind != syntax::ParameterKind::Variadic)
        return std::nullopt;
    return static_cast<uint32_t>(parameters.size() - 1);
}

Lowerer::Parameters Lowerer::bindParameters(std::span<syntax::Parameter const> parameters)
{
    auto result = Parameters {};
    for (auto const& parameter: parameters)
    {
        auto const& target = *parameter.pattern;
        auto const type = typeOf(target);
        auto const* const name = std::get_if<syntax::NamePattern>(&target.node);
        if (parameter.passing == syntax::Passing::Change)
        {
            auto const cell = newLocal(_tree.types().intern(typedtree::RefType { type }));
            auto const text = name == nullptr ? std::string {} : name->name;
            result.params.push_back({ .local = cell, .name = text, .type = _body.locals.back().type });
            if (name != nullptr)
                result.lent.push_back({ .cell = cell, .variable = bindName(target, true), .name = &target });
            continue;
        }
        auto const local = name == nullptr ? newLocal(type) : bindName(target);
        result.params.push_back(
            { .local = local, .name = name == nullptr ? std::string {} : name->name, .type = type });
        // Nothing has to be taken out of `_`, `()` and the like.
        if (name != nullptr || !hasNames(target))
            continue;
        result.parts.push_back(
            { .local = local, .type = type, .pattern = pattern(target), .range = target.range });
    }
    return result;
}

ExprId Lowerer::functionBody(Parameters const& parameters, FunctionParts const& function, TypeId resultType)
{
    auto result = givingBack(parameters, function, resultType, [&](Position outer) {
        auto const names = function.parameters | std::views::transform([](auto const& parameter) {
                               return static_cast<syntax::Pattern const*>(parameter.pattern.get());
                           })
                           | std::ranges::to<std::vector>();
        return finishing(names, resultType, function.body->range, outer, [&](Position position) {
            return betweenClauses(function, resultType, position);
        });
    });
    for (auto const& part: parameters.parts | std::views::reverse)
        result = takeApart(localAt(part.local, part.range), part.pattern, result, function.body->range);
    return result;
}

ExprId Lowerer::betweenClauses(FunctionParts const& function, TypeId result, Position position)
{
    using enum syntax::ClauseKind;
    auto const& body = *function.body;
    auto const* const own = function.definition == nullptr ? nullptr : &function.definition->clauses;
    auto statements = std::vector<ExprId> {};
    for (auto const& parameter: function.parameters)
        if (auto const* const target = targetOf(parameter.pattern->id);
            target != nullptr && conditionOf(parameter.type.get())
            && std::holds_alternative<syntax::NamePattern>(parameter.pattern->node))
            addKnown(statements, parameter.type.get(), _body.names.at(std::get<LocalRef>(*target).local));
        else
            addKnown(statements, *parameter.pattern);
    for (auto const* const clauses: { own, function.clauses })
        if (clauses != nullptr)
            addChecks(statements, *clauses, Requires);
    if (own != nullptr)
        addMeasures(statements, *own);
    // In front of a whole `fun`, `result` is not what that gives, see ClauseFinder.
    auto const* const promises = function.clauses != nullptr ? function.clauses : own;
    if (promises == nullptr || _promises == Promises::Proven
        || (!std::ranges::contains(promises->conditions, Ensures, &syntax::Clause::kind)
            && !conditionOf(function.result)))
    {
        if (statements.empty())
            return lower(body, position);
        statements.push_back(lower(body, position));
        return add(typedtree::BlockExpr {}, result, body.range, std::move(statements));
    }

    // The result is looked at behind the body, so nothing in it is a tail call.
    if (!_body.exits.empty())
        _body.exits.back().promises = promises;
    auto const value = lower(body, Position::Inner);
    auto const local = newLocal(result);
    statements.push_back(add(typedtree::LetExpr { .local = local, .name = "result", .isMutable = false },
                             _unit,
                             body.range,
                             { value }));
    addKnown(statements, function.result, local);
    addPromises(statements, *promises, local);
    statements.push_back(localAt(local, body.range));
    return add(typedtree::BlockExpr {}, result, body.range, std::move(statements));
}

void Lowerer::addPromises(std::vector<ExprId>& statements, syntax::Clauses const& clauses, LocalId local)
{
    auto const outside = std::exchange(_clauseResult, local);
    addChecks(statements, clauses, syntax::ClauseKind::Ensures);
    _clauseResult = outside;
}

void Lowerer::addChecks(std::vector<ExprId>& statements,
                        syntax::Clauses const& clauses,
                        syntax::ClauseKind kind)
{
    /// What the mark of a clause is.
    struct Row
    {
        syntax::ClauseKind clause {};
        typedtree::MarkKind mark {};
    };

    static constexpr auto Rows = std::to_array<Row>({
        { .clause = syntax::ClauseKind::Requires, .mark = typedtree::MarkKind::Requires },
        { .clause = syntax::ClauseKind::Ensures, .mark = typedtree::MarkKind::Ensures },
        { .clause = syntax::ClauseKind::Invariant, .mark = typedtree::MarkKind::Invariant },
    });
    auto const* const row = syntax::findRow(Rows, kind, &Row::clause);
    for (auto const& clause: clauses.conditions)
    {
        if (row == nullptr || clause.kind != kind)
            continue;
        auto const outside = _clauseResult;
        // For a result it means the body, which can be the name of something else.
        auto const isOfParameter = clause.self && kind == syntax::ClauseKind::Requires;
        if (auto const* const parameter = isOfParameter ? targetOf(*clause.self) : nullptr)
            _clauseResult = _body.names.at(std::get<LocalRef>(*parameter).local);
        statements.push_back(checkOf(*clause.condition, row->mark, clause.range));
        _clauseResult = outside;
    }
}

void Lowerer::addMeasures(std::vector<ExprId>& statements, syntax::Clauses const& clauses)
{
    auto const bigint = primitive(typedtree::Primitive::BigInt);
    auto const isWhole = [&](syntax::Expr const& expr) {
        auto const* const known = typeAs<typedtree::PrimitiveType>(typeOf(expr));
        auto const kind = known == nullptr ? typedtree::NumberClass::None
                                           : typedtree::primitiveInfo(known->primitive).numberClass;
        return kind != typedtree::NumberClass::None && kind != typedtree::NumberClass::Float;
    };
    for (auto const& clause: clauses.conditions)
    {
        if (clause.kind != syntax::ClauseKind::Decreases)
            continue;
        auto const* whole = clause.condition.get();
        while (auto const* const paren = std::get_if<syntax::Paren>(&whole->node))
            whole = paren->inner.get();
        auto parts = std::vector<syntax::Expr const*> {};
        if (auto const* const tuple = std::get_if<syntax::Tuple>(&whole->node))
            for (auto const& element: tuple->elements)
                parts.push_back(element.get());
        else
            parts.push_back(whole);
        // Of a list or union, only a part is passed on, which needs no proof; or it stays without one.
        if (!std::ranges::all_of(parts, [&](syntax::Expr const* part) { return isWhole(*part); }))
            return;
        for (auto const* const part: parts)
        {
            auto const value = lower(*part);
            auto const number = sameNumbers(value, value, bigint).first;
            auto const zero = add(typedtree::IntExpr { "0" }, bigint, clause.range);
            auto const holds = add(typedtree::CompareExpr { typedtree::CompareOp::Ge },
                                   primitive(typedtree::Primitive::Bool),
                                   clause.range,
                                   { number, zero });
            statements.push_back(checkThat(holds, typedtree::MarkKind::Decreases, clause.range));
        }
    }
}

ExprId Lowerer::checkOf(syntax::Expr const& condition, typedtree::MarkKind kind, SourceRange range)
{
    return checkThat(lower(condition), kind, range);
}

ExprId Lowerer::checkThat(ExprId holds, typedtree::MarkKind kind, SourceRange range)
{
    auto otherwise = typedtree::Expr {
        .kind = typedtree::UnreachableExpr {}, .type = _unit, .range = range, .children = {}, .marks = {}
    };
    otherwise.marks.push_back(_tree.addMark({ .kind = kind, .range = range }));
    ++_exprCount;
    auto const stop = _tree.addExpr(std::move(otherwise));
    return add(typedtree::IfExpr {}, _unit, range, { holds, unitAt(range), stop });
}

ExprId Lowerer::takeApart(ExprId value, PatternId pattern, ExprId body, SourceRange range)
{
    auto const type = _tree.expr(body).type;
    return add(typedtree::MatchExpr { { { .pattern = pattern, .guard = {}, .body = body } } },
               type,
               range,
               { value });
}

ExprId Lowerer::lambda(TypeId type,
                       SourceRange range,
                       std::function<std::pair<std::vector<typedtree::Param>, ExprId>()> const& body)
{
    _body.frames.emplace_back();
    auto [params, result] = body();
    auto const frame = std::move(_body.frames.back());
    _body.frames.pop_back();
    return add(typedtree::LambdaExpr { .params = std::move(params),
                                       .captures = { frame.captures.begin(), frame.captures.end() },
                                       .notChecked = notCheckedIn(frame) },
               type,
               range,
               { result });
}

ExprId Lowerer::lambda(FunctionParts const& function, TypeId type, SourceRange range)
{
    return lambda(type, range, [&] {
        leaveOut(clausesOf(function));
        auto bound = bindParameters(function.parameters);
        auto const exit = Exit { .target = {}, .type = resultOf(type, bound.params.size()) };
        auto const lowered = within(exit, [&] { return functionBody(bound, function, exit.type); });
        return std::pair { std::move(bound.params), lowered };
    });
}

// {{{ Types with a condition

std::optional<typedtree::Target> Lowerer::conditionOf(std::string const& module, std::string_view type)
{
    auto const name = typedtree::conditionName(type);
    if (module.empty() || module == _declarations.ownModule())
    {
        auto const& bindings = _file.resolved.bindings;
        auto const own = std::ranges::find(bindings, name, &ResolvedBinding::name);
        if (own == bindings.end())
            return std::nullopt;
        auto const binding = typedtree::BindingId { static_cast<uint32_t>(own - bindings.begin()) };
        // What stands in front of the type can be called by the condition, with a value that does not fulfil
        // it. So it must not count on it, and a condition that makes a value of its own type would never end.
        if (binding >= _tree.nextBindingId())
            return std::nullopt;
        return TopLevelRef { binding };
    }
    auto const* const home = _declarations.findModule(module);
    if (home == nullptr || !home->values.contains(name))
        return std::nullopt;
    auto target = ImportRef { .module = module, .name = name };
    if (_uses.import(target) == nullptr)
        return std::nullopt;
    return target;
}

ExprId Lowerer::fulfils(ExprId value,
                        typedtree::Target const& condition,
                        std::vector<TypeId> typeArguments,
                        SourceRange range)
{
    return add(typedtree::CallDirectExpr { .target = condition,
                                           .typeArguments = std::move(typeArguments),
                                           .position = Position::Inner },
               primitive(typedtree::Primitive::Bool),
               range,
               { value });
}

ExprId Lowerer::checkedValue(ExprId value,
                             typedtree::Target const& condition,
                             std::vector<TypeId> const& typeArguments,
                             SourceRange range)
{
    auto const type = _tree.expr(value).type;
    auto const local = newLocal(type);
    auto const let = add(typedtree::LetExpr { .local = local, .name = {} }, _unit, range, { value });
    auto const holds = fulfils(localAt(local, range), condition, typeArguments, range);
    return add(typedtree::BlockExpr {},
               type,
               range,
               { let, checkThat(holds, typedtree::MarkKind::Where, range), localAt(local, range) });
}

ExprId Lowerer::checkedNew(ExprId value)
{
    auto const type = _tree.expr(value).type;
    auto const range = _tree.expr(value).range;
    auto const* const known = typeAs<typedtree::NamedType>(type);
    if (known == nullptr)
        return value;
    auto const named = *known;
    auto statements = std::vector<ExprId> {};
    auto const whole = withCheckedParts(value, named, statements);
    if (!statements.empty())
        statements.push_back(whole);
    auto const checked =
        statements.empty() ? value : add(typedtree::BlockExpr {}, type, range, std::move(statements));
    auto const condition = conditionOf(named.module, named.name);
    return condition ? checkedValue(checked, *condition, named.arguments, range) : checked;
}

ExprId Lowerer::withCheckedParts(ExprId value,
                                 typedtree::NamedType const& type,
                                 std::vector<ExprId>& statements)
{
    auto const expr = _tree.expr(value);
    auto names = std::vector<std::string> {};
    if (auto const* const record = std::get_if<typedtree::RecordExpr>(&expr.kind))
        names = record->fields;
    else if (auto const* const update = std::get_if<typedtree::UpdateRecordExpr>(&expr.kind))
        names = update->fields;
    else if (auto const* const choice = std::get_if<typedtree::CaseExpr>(&expr.kind))
        for (auto const index: std::views::iota(std::size_t { 0 }, expr.children.size()))
            names.push_back(std::format("{}.{}", choice->name, index));
    auto conditions = std::vector<std::optional<typedtree::Target>> {};
    for (auto const& name: names)
        conditions.push_back(conditionOf(type.module, std::format("{}.{}", type.name, name)));
    if (std::ranges::none_of(conditions, &std::optional<typedtree::Target>::has_value))
        return value;

    // All parts are computed first, in their order, and only then looked at.
    auto locals = std::vector<ExprId> {};
    auto const place = expr.range;
    auto own = std::vector<LocalId> {};
    for (auto const child: expr.children)
    {
        own.push_back(newLocal(_tree.expr(child).type));
        statements.push_back(add(typedtree::LetExpr { .local = own.back(), .name = {} },
                                 _unit,
                                 _tree.expr(child).range,
                                 { child }));
        locals.push_back(localAt(own.back(), place));
    }
    // The first child of an update is the record itself.
    auto const first = own.size() - names.size();
    for (auto const& [index, condition]: std::views::enumerate(conditions))
        if (condition)
        {
            auto const child = first + static_cast<std::size_t>(index);
            auto const range = _tree.expr(expr.children[child]).range;
            statements.push_back(checkThat(fulfils(localAt(own[child], range), *condition, {}, range),
                                           typedtree::MarkKind::Where,
                                           range));
        }
    return add(expr.kind, expr.type, expr.range, std::move(locals));
}

std::optional<typedtree::Target> Lowerer::conditionOf(syntax::TypeExpr const* type)
{
    auto const* const target = type ? targetOf(type->id) : nullptr;
    auto const* const name = target == nullptr ? nullptr : std::get_if<TypeRef>(target);
    // The arguments of a generic one would have to be found out first.
    auto const* const written = type ? std::get_if<syntax::NamedType>(&type->node) : nullptr;
    if (name == nullptr || name->module == BuiltinModule || written == nullptr || !written->arguments.empty())
        return std::nullopt;
    return conditionOf(name->module, name->name);
}

void Lowerer::addKnown(std::vector<ExprId>& statements, syntax::TypeExpr const* type, LocalId local)
{
    if (auto const condition = conditionOf(type))
        statements.push_back(checkThat(fulfils(localAt(local, type->range), *condition, {}, type->range),
                                       typedtree::MarkKind::Known,
                                       type->range));
}

std::optional<typedtree::Target> Lowerer::conditionAt(syntax::NodeId node)
{
    auto const known = _file.conditions.find(node);
    return known == _file.conditions.end() ? std::nullopt
                                           : conditionOf(known->second.module, known->second.name);
}

void Lowerer::addKnown(std::vector<ExprId>& statements, syntax::Pattern const& pattern)
{
    for (auto const* const name: namesOf(pattern))
    {
        auto const* const target = targetOf(name->id);
        auto const* const local = target == nullptr ? nullptr : std::get_if<LocalRef>(target);
        if (local == nullptr)
            continue;
        if (auto const condition = conditionAt(name->id))
            statements.push_back(checkThat(
                fulfils(localAt(_body.names.at(local->local), name->range), *condition, {}, name->range),
                typedtree::MarkKind::Known,
                name->range));
    }
}

ExprId Lowerer::behindKnown(syntax::Pattern const& pattern, ExprId value)
{
    auto statements = std::vector<ExprId> {};
    addKnown(statements, pattern);
    if (statements.empty())
        return value;
    auto const type = _tree.expr(value).type;
    auto const range = _tree.expr(value).range;
    statements.push_back(value);
    return add(typedtree::BlockExpr {}, type, range, std::move(statements));
}

ExprId Lowerer::withKnown(ExprId value, syntax::NodeId node)
{
    auto const condition = conditionAt(node);
    if (!condition)
        return value;
    auto const type = _tree.expr(value).type;
    auto const range = _tree.expr(value).range;
    auto const local = newLocal(type);
    auto const let = add(typedtree::LetExpr { .local = local, .name = {} }, _unit, range, { value });
    auto const holds = fulfils(localAt(local, range), *condition, {}, range);
    return add(typedtree::BlockExpr {},
               type,
               range,
               { let, checkThat(holds, typedtree::MarkKind::Known, range), localAt(local, range) });
}

// }}}

} // namespace endo::frontend
