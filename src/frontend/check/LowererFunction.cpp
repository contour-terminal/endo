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
        addValues(parameter, local);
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
        auto const outside = _body.values;
        auto bound = bindParameters(function.parameters);
        auto const exit = Exit { .target = {}, .type = resultOf(type, bound.params.size()) };
        auto const lowered = within(exit, [&] { return functionBody(bound, function, exit.type); });
        _body.values = outside;
        return std::pair { std::move(bound.params), lowered };
    });
}

// {{{ Types with a condition

std::optional<typedtree::Target> Lowerer::conditionOf(std::string const& module, std::string_view type)
{
    // One that depends on values is checked where the type is written with them.
    auto const function = conditionFunction(module, type);
    return function && function->arity == 1 ? std::optional { function->target } : std::nullopt;
}

std::optional<Lowerer::ConditionFunction> Lowerer::conditionFunction(std::string const& module,
                                                                     std::string_view type)
{
    auto const name = typedtree::conditionName(type);
    if (module.empty() || module == _declarations.ownModule())
    {
        auto const& bindings = _file.resolved.bindings;
        if (!_conditionBindings)
        {
            _conditionBindings.emplace();
            for (auto const& [index, binding]: std::views::enumerate(bindings))
                if (typedtree::isConditionName(binding.name))
                    _conditionBindings->emplace(binding.name,
                                                typedtree::BindingId { static_cast<uint32_t>(index) });
        }
        auto const own = _conditionBindings->find(name);
        if (own == _conditionBindings->end())
            return std::nullopt;
        auto const binding = own->second;
        // What stands in front of the type can be called by the condition, with a value that does not fulfil
        // it. So it must not count on it, and a condition that makes a value of its own type would never end.
        if (binding >= _tree.nextBindingId())
            return std::nullopt;
        return ConditionFunction { .target = TopLevelRef { binding },
                                   .arity = bindings.at(std::to_underlying(binding)).arity };
    }
    auto const* const home = _declarations.findModule(module);
    if (home == nullptr || !home->values.contains(name))
        return std::nullopt;
    auto target = ImportRef { .module = module, .name = name };
    if (_uses.import(target) == nullptr)
        return std::nullopt;
    return ConditionFunction { .target = target, .arity = home->values.find(name)->second.arity };
}

ExprId Lowerer::holdsFor(ConditionFunction const& condition, std::vector<ExprId> values, SourceRange range)
{
    return add(typedtree::CallDirectExpr { .target = condition.target,
                                           .typeArguments = {},
                                           .position = Position::Inner },
               primitive(typedtree::Primitive::Bool),
               range,
               std::move(values));
}

ExprId Lowerer::checkedCall(ConditionFunction const& needs,
                            std::vector<ExprId> arguments,
                            TypeId type,
                            SourceRange range,
                            Position position)
{
    auto statements = std::vector<ExprId> {};
    auto values = std::vector<ExprId> {};
    for (auto& argument: arguments | std::views::drop(1) | std::views::take(needs.arity))
    {
        auto const local = newLocal(_tree.expr(argument).type);
        statements.push_back(add(typedtree::LetExpr { .local = local, .name = {} },
                                 _unit,
                                 _tree.expr(argument).range,
                                 { argument }));
        argument = localAt(local, range);
        values.push_back(localAt(local, range));
    }
    statements.push_back(
        checkThat(holdsFor(needs, std::move(values), range), typedtree::MarkKind::Where, range));
    statements.push_back(add(typedtree::CallIndirectExpr { position }, type, range, std::move(arguments)));
    return add(typedtree::BlockExpr {}, type, range, std::move(statements));
}

void Lowerer::relyOnCallee(typedtree::Target const& callee, std::span<ExprId> arguments)
{
    if (std::holds_alternative<typedtree::BuiltinRef>(callee))
        return;
    auto const* const import = std::get_if<ImportRef>(&callee);
    auto const* const own = std::get_if<TopLevelRef>(&callee);
    if (import == nullptr && own == nullptr)
        return;
    for (auto const& [index, argument]: std::views::enumerate(arguments))
    {
        if (typeAs<typedtree::FunctionType>(_tree.expr(argument).type) == nullptr)
            continue;
        auto const& name =
            own == nullptr ? import->name : _file.resolved.bindings.at(std::to_underlying(own->binding)).name;
        auto const condition =
            conditionFunction(import == nullptr ? std::string {} : import->module,
                              typedtree::conditionOfParameter(name, static_cast<std::size_t>(index)));
        if (condition)
            argument = relyingOn(*condition, argument);
    }
}

std::optional<typedtree::ExprKind> Lowerer::directCallOf(typedtree::ExprKind const& function,
                                                         uint32_t arguments) const
{
    auto const call = [&](typedtree::Target const& target, std::vector<TypeId> const& types) {
        return typedtree::ExprKind { typedtree::CallDirectExpr {
            .target = target, .typeArguments = types, .position = Position::Tail } };
    };
    if (auto const* const own = std::get_if<typedtree::TopLevelExpr>(&function))
        if (_topLevel.at(std::to_underlying(own->target.binding)).arity == arguments)
            return call(own->target, own->typeArguments);
    if (auto const* const import = std::get_if<typedtree::ImportExpr>(&function))
        if (_declarations.findModule(import->target.module)->values.at(import->target.name).arity
            == arguments)
            return call(import->target, import->typeArguments);
    return std::nullopt;
}

ExprId Lowerer::relyingOn(ConditionFunction const& condition, ExprId argument)
{
    auto const type = _tree.expr(argument).type;
    auto const range = _tree.expr(argument).range;
    auto const kind = _tree.expr(argument).kind;
    // Nobody knows the conditions of what comes out of an expression.
    auto const direct = directCallOf(kind, condition.arity);
    if (!direct && !std::holds_alternative<typedtree::LambdaExpr>(kind))
        return argument;
    return lambda(type, range, [&] {
        noteUses(argument);
        auto params = std::vector<typedtree::Param> {};
        auto values = std::vector<ExprId> {};
        auto rest = type;
        for ([[maybe_unused]] auto const number: std::views::iota(uint32_t { 0 }, condition.arity))
        {
            auto const* const function = typeAs<typedtree::FunctionType>(rest);
            auto const parameter = function == nullptr ? _unit : function->parameter;
            rest = resultOf(rest, 1);
            params.push_back({ .local = newLocal(parameter), .name = {}, .type = parameter });
            values.push_back(localAt(params.back().local, range));
        }
        auto statements = std::vector { checkThat(
            holdsFor(condition, std::move(values), range), typedtree::MarkKind::Known, range) };
        auto call = std::vector<ExprId> {};
        if (!direct)
        {
            // With a name, the prover asks at the call whether its own conditions hold.
            auto const name = newLocal(type);
            statements.push_back(
                add(typedtree::LetExpr { .local = name, .name = {} }, _unit, range, { argument }));
            call.push_back(localAt(name, range));
        }
        for (auto const& param: params)
            call.push_back(localAt(param.local, range));
        statements.push_back(
            add(direct ? *direct : typedtree::ExprKind { typedtree::CallIndirectExpr { Position::Tail } },
                rest,
                range,
                std::move(call)));
        auto const result = add(typedtree::BlockExpr {}, rest, range, std::move(statements));
        return std::pair { std::move(params), result };
    });
}

void Lowerer::addValues(syntax::Parameter const& parameter, LocalId local)
{
    auto const* const own = std::get_if<syntax::NamePattern>(&parameter.pattern->node);
    if (own != nullptr && own->name.starts_with("'"))
    {
        _body.values.insert_or_assign(own->name.substr(1),
                                      ValueSource { .local = local, .equation = {}, .type = {} });
        return;
    }
    auto const* const type = parameter.type ? std::get_if<syntax::NamedType>(&parameter.type->node) : nullptr;
    auto const* const target = type == nullptr ? nullptr : targetOf(parameter.type->id);
    auto const* const name = target == nullptr ? nullptr : std::get_if<TypeRef>(target);
    if (name == nullptr || type->condition != syntax::ValueCondition::Taken)
        return;
    for (auto const& [index, argument]: std::views::enumerate(type->arguments))
        if (auto const* const tick = std::get_if<syntax::TickType>(&argument->node))
            if (auto const equation =
                    conditionFunction(name->module, std::format("{}.'{}", name->name, index)))
                _body.values.try_emplace(
                    tick->name,
                    ValueSource { .local = local, .equation = equation->target, .type = parameter.type->id });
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
    return knownValue(value, conditionAt(node));
}

ExprId Lowerer::knownValue(ExprId value, std::optional<typedtree::Target> const& condition)
{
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
