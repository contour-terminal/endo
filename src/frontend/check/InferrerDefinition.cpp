// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <ranges>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/check/Inferrer.hpp>
#include <frontend/syntax/Table.hpp>

/// Definitions, patterns, and types as written.
namespace endo::frontend
{

namespace
{
    using typedtree::Primitive;

    /// @return Whether the right side of a definition is a `fun`, maybe in parentheses.
    [[nodiscard]] bool isLambda(syntax::Expr const& expr)
    {
        auto const* inner = &expr;
        while (auto const* const paren = std::get_if<syntax::Paren>(&inner->node))
            inner = paren->inner.get();
        return std::holds_alternative<syntax::Lambda>(inner->node);
    }

    /// @return Whether a definition can stand in a `let rec`.
    [[nodiscard]] bool isFunction(syntax::Binding const& binding)
    {
        return std::holds_alternative<syntax::NamePattern>(binding.target->node)
               && (!binding.parameters.empty() || isLambda(*binding.body));
    }
} // namespace

// {{{ Definitions

bool Inferrer::isCase(syntax::Expr const& expr) const
{
    auto const* const target = targetOf(expr.id);
    return target != nullptr
           && (std::holds_alternative<CaseRef>(*target) || std::holds_alternative<TypeRef>(*target));
}

bool Inferrer::isFunctionOrLiteral(syntax::Expr const& expr) const
{
    auto const areAll = [&](std::vector<syntax::ExprPtr> const& parts) {
        return std::ranges::all_of(parts, [&](auto const& part) { return isFunctionOrLiteral(*part); });
    };
    if (auto const* const paren = std::get_if<syntax::Paren>(&expr.node))
        return isFunctionOrLiteral(*paren->inner);
    if (auto const* const tuple = std::get_if<syntax::Tuple>(&expr.node))
        return areAll(tuple->elements);
    if (auto const* const list = std::get_if<syntax::List>(&expr.node))
        return areAll(list->elements);
    if (auto const* const call = std::get_if<syntax::Call>(&expr.node))
        return isCase(*call->callee) && areAll(call->arguments);
    return isCase(expr) || std::holds_alternative<syntax::Lambda>(expr.node)
           || std::holds_alternative<syntax::PlaceholderLambda>(expr.node)
           || std::holds_alternative<syntax::NumberLit>(expr.node)
           || std::holds_alternative<syntax::StringLit>(expr.node)
           || std::holds_alternative<syntax::BoolLit>(expr.node)
           || std::holds_alternative<syntax::UnitLit>(expr.node);
}

bool Inferrer::isGeneric(syntax::Let const& let, syntax::Binding const& binding) const
{
    return let.kind == syntax::LetKind::Plain
           && std::holds_alternative<syntax::NamePattern>(binding.target->node)
           && (!binding.parameters.empty() || isFunctionOrLiteral(*binding.body));
}

void Inferrer::notRecursive(syntax::Pattern const& pattern)
{
    auto const* const name = std::get_if<syntax::NamePattern>(&pattern.node);
    _errors.report(pattern.range,
                   name == nullptr ? std::string { "this is not a function" }
                                   : std::format("'{}' is not a function", name->name),
                   "define it before the 'let rec'");
}

void Inferrer::visit(syntax::Stmt const& statement, syntax::Let const& let)
{
    if (let.kind == syntax::LetKind::Use || let.kind == syntax::LetKind::Manual)
        notSupported(statement.range, not_supported::LetUse);

    auto const firstNumber = _unifier.numberCount();
    auto const firstOpenUse = _openUses.size();
    ++_level;
    // One for the whole group, so that 'a is the same type in all of its definitions.
    _typeVariables.emplace_back();
    auto heads = std::vector<Head> {};
    for (auto const& binding: let.bindings)
        heads.push_back(headOf(binding));
    if (let.recursion == syntax::Recursion::Recursive)
        for (auto&& [binding, head]: std::views::zip(let.bindings, heads))
        {
            if (!isFunction(binding))
            {
                // Its uses in the group cause no further errors.
                notRecursive(*binding.target);
                head.type = head.result = _unifier.any();
                bind(*binding.target, head.type);
            }
            else
                define(binding.target->id,
                       { .scheme = { .type = head.type, .variables = {} },
                         .fixedArguments = head.fixedArguments,
                         .open = binding.target->id });
        }
    for (auto const& [binding, head]: std::views::zip(let.bindings, heads))
        inferBody(binding, head);
    _typeVariables.pop_back();
    --_level;
    _unifier.settleNumbers(firstNumber, _level);

    // What has one type only comes first: a type that it shares with a function is not generic there.
    for (auto const isGenericNext: { false, true })
        for (auto const& [binding, head]: std::views::zip(let.bindings, heads))
            if (isGeneric(let, binding) == isGenericNext)
                finish(let, binding, head);
    for (auto const& openUse: _openUses | std::views::drop(firstOpenUse))
        if (auto const& scheme = _result.definitions.at(openUse.definition); !scheme.variables.empty())
            _result.typeArguments.insert_or_assign(openUse.node, scheme.variables);
    _openUses.resize(firstOpenUse);
}

Inferrer::Head Inferrer::headOf(syntax::Binding const& binding)
{
    auto head = Head {};
    auto const* const target = targetOf(binding.target->id);
    auto const* const topLevel = target == nullptr ? nullptr : std::get_if<TopLevelRef>(target);
    if (topLevel != nullptr
        && _file.bindings[std::to_underlying(topLevel->binding)].kind == BindingKind::Function)
        head.locals.emplace();
    swapLocals(head);
    for (auto const& parameter: binding.parameters)
    {
        if (parameter.kind == syntax::ParameterKind::Variadic)
            head.fixedArguments = static_cast<uint32_t>(head.parameters.size());
        head.parameters.push_back(parameterType(parameter));
        bind(*parameter.pattern, head.parameters.back());
    }
    head.result = typeOr(binding.type, fresh());
    head.type = head.result;
    for (auto const parameter: head.parameters | std::views::reverse)
        head.type = _unifier.function(parameter, head.type);
    swapLocals(head);
    return head;
}

void Inferrer::swapLocals(Head& head)
{
    if (head.locals)
        std::swap(_locals, *head.locals);
}

void Inferrer::inferBody(syntax::Binding const& binding, Head& head)
{
    swapLocals(head);
    checkClauses(binding.clauses, head.result);
    check(*binding.body, head.result);
    swapLocals(head);
}

void Inferrer::finish(syntax::Let const& let, syntax::Binding const& binding, Head const& head)
{
    if (_unifier.isTooLarge(head.type))
    {
        _errors.tooLarge(binding.target->range);
        _unifier.giveUp(head.type);
        bind(*binding.target, _unifier.any());
        return;
    }
    if (isGeneric(let, binding))
        finishGeneric(*binding.target, head);
    else
        finishValue(let, *binding.target, head.type);
}

void Inferrer::finishGeneric(syntax::Pattern const& pattern, Head const& head)
{
    _result.typeOf[std::to_underlying(pattern.id)] = head.type;
    define(pattern.id,
           { .scheme = _unifier.generalise(head.type, _level),
             .fixedArguments = head.fixedArguments,
             .open = {} });
}

void Inferrer::finishValue(syntax::Let const& let, syntax::Pattern const& pattern, TermId type)
{
    auto const parts = _unifier.partsFirst(type);
    auto const ownVariable = std::ranges::find_if(parts, [&](TermId part) {
        return _unifier.kind(part) == TermKind::Rigid && _unifier.state(part).level > _level;
    });
    if (ownVariable != parts.end())
    {
        _errors.report(pattern.range,
                       std::format("only functions and literals can have the type variable '{}",
                                   _unifier.state(*ownVariable).name),
                       "write a type in its place, such as i64");
        _result.reported.insert(*ownVariable);
        type = _unifier.any();
    }
    _unifier.moveOut(type, _level);

    auto const* const target = targetOf(pattern.id);
    auto const isTopLevel = target != nullptr && std::holds_alternative<TopLevelRef>(*target);
    if (let.kind == syntax::LetKind::Mutable && isTopLevel && !_unifier.limit(type, TypeLimit::FunctionFree))
    {
        _errors.report(pattern.range, "a 'let mut' at the top level cannot hold a function");
        type = _unifier.any();
    }
    bind(pattern, type, let.kind == syntax::LetKind::Mutable ? Mutability::Mutable : Mutability::Fixed);
}

TermId Inferrer::parameterType(syntax::Parameter const& parameter)
{
    if (parameter.kind == syntax::ParameterKind::Single)
        return typeOr(parameter.type, fresh());
    auto const list = _unifier.make(TermKind::List, { fresh() });
    if (!parameter.type)
        return list;
    auto const type = typeFrom(*parameter.type);
    if (auto const isList = _unifier.unify(list, type); !isList)
        _errors.mismatch(parameter.type->range, list, type, isList.error());
    return list;
}

void Inferrer::checkClauses(syntax::Clauses const& clauses, std::optional<TermId> result)
{
    for (auto const& clause: clauses.conditions)
    {
        if (clause.kind == syntax::ClauseKind::Decreases)
            check(*clause.condition, freshNumber(WholeNumbers));
        else if (clause.kind == syntax::ClauseKind::Ensures && result)
            checkCondition(*clause.condition, "result", *result);
        else
            check(*clause.condition, primitive(Primitive::Bool));
    }
}

void Inferrer::checkCondition(syntax::Expr const& condition, std::string const& name, TermId type)
{
    _conditionNames.emplace_back(name, type);
    check(condition, primitive(Primitive::Bool));
    _conditionNames.pop_back();
}

// }}}
// {{{ Patterns

void Inferrer::bind(syntax::Pattern const& pattern, TermId type, Mutability mutability)
{
    _result.typeOf[std::to_underlying(pattern.id)] = type;
    std::visit([&](auto const& node) { visit(pattern, node, type, mutability); }, pattern.node);
}

void Inferrer::visit(syntax::Pattern const& /*pattern*/,
                     syntax::WildcardPattern const& /*node*/,
                     TermId /*type*/,
                     Mutability /*mutability*/)
{
}

void Inferrer::visit(syntax::Pattern const& pattern,
                     syntax::NamePattern const& /*node*/,
                     TermId type,
                     Mutability mutability)
{
    define(pattern.id,
           { .scheme = { .type = type, .variables = {} },
             .mutability = mutability,
             .fixedArguments = {},
             .open = {} });
}

void Inferrer::visit(syntax::Pattern const& /*pattern*/,
                     syntax::LiteralPattern const& node,
                     TermId type,
                     Mutability /*mutability*/)
{
    check(*node.literal, type);
}

void Inferrer::visit(syntax::Pattern const& pattern,
                     syntax::TuplePattern const& node,
                     TermId type,
                     Mutability mutability)
{
    auto parts = std::vector<TermId> {};
    for ([[maybe_unused]] auto const& element: node.elements)
        parts.push_back(fresh());
    auto const tuple = _unifier.make(TermKind::Tuple, parts);
    if (auto const isTuple = _unifier.unify(type, tuple); !isTuple)
    {
        _errors.mismatch(pattern.range, type, tuple, isTuple.error());
        _unifier.giveUp(tuple);
    }
    for (auto const& [element, part]: std::views::zip(node.elements, parts))
        bind(*element, part, mutability);
}

void Inferrer::visit(syntax::Pattern const& /*pattern*/,
                     syntax::ErrorPattern const& /*node*/,
                     TermId type,
                     Mutability /*mutability*/)
{
    _unifier.giveUp(type);
}

// }}}
// {{{ Types as written

TermId Inferrer::typeFrom(syntax::TypeExpr const& type)
{
    return std::visit([&](auto const& node) { return visit(type, node); }, type.node);
}

TermId Inferrer::typeOr(syntax::TypePtr const& type, TermId otherwise)
{
    return type ? typeFrom(*type) : otherwise;
}

TermId Inferrer::visit(syntax::TypeExpr const& type, syntax::NamedType const& node)
{
    auto arguments = std::vector<TermId> {};
    for (auto const& argument: node.arguments)
        arguments.push_back(typeFrom(*argument));

    auto const* const target = targetOf(type.id);
    auto const* const name = target == nullptr ? nullptr : std::get_if<TypeRef>(target);
    if (name == nullptr)
        return _unifier.any(); // The name has been reported.
    auto const isOwn = name->module.empty();
    if (!isOwn && name->module != BuiltinModule)
    {
        if (_typeUse == TypeUse::Check)
            notSupported(type.range, not_supported::Imports);
        return _unifier.any();
    }

    auto const typeName = TypeName { .module = name->module, .name = name->name };
    if (isOwn && !_declared.parametersOf(typeName))
        return _unifier.any(); // The declaration has been reported.
    auto const* const constructor =
        isOwn ? nullptr : syntax::findRow(TypeConstructorInfos, name->name, &TypeConstructorInfo::name);
    auto const arity =
        constructor == nullptr ? _declared.parametersOf(typeName).value_or(0) : constructor->arity;
    if (arguments.size() != arity)
    {
        if (_typeUse == TypeUse::Check)
            _errors.report(type.range,
                           std::format("the type '{}' needs {} type argument{}, but {} {} given",
                                       name->name,
                                       arity == 0 ? "no" : std::to_string(arity),
                                       arity == 1 ? "" : "s",
                                       arguments.size(),
                                       arguments.size() == 1 ? "is" : "are"));
        return _unifier.any();
    }
    if (constructor != nullptr)
        return _unifier.make(constructor->kind, std::move(arguments));
    if (auto const known = isOwn ? std::nullopt : primitiveNamed(name->name))
        return primitive(*known);
    return _unifier.named(typeName, std::move(arguments));
}

TermId Inferrer::visit(syntax::TypeExpr const& /*type*/, syntax::TickType const& node)
{
    for (auto const& known: _typeVariables | std::views::reverse)
        if (auto const variable = known.find(node.name); variable != known.end())
            return variable->second;
    return _typeVariables.back().emplace(node.name, _unifier.rigid(_level, node.name)).first->second;
}

TermId Inferrer::visit(syntax::TypeExpr const& /*type*/, syntax::UnitType const& /*node*/)
{
    return primitive(Primitive::Unit);
}

TermId Inferrer::visit(syntax::TypeExpr const& /*type*/, syntax::TupleType const& node)
{
    auto parts = std::vector<TermId> {};
    for (auto const& element: node.elements)
        parts.push_back(typeFrom(*element));
    return _unifier.make(TermKind::Tuple, std::move(parts));
}

TermId Inferrer::visit(syntax::TypeExpr const& /*type*/, syntax::FunctionType const& node)
{
    auto const outside = _conditionNames.size();
    auto parameters = std::vector<TermId> {};
    for (auto const& parameter: node.parameters)
    {
        parameters.push_back(typeFrom(*parameter.type));
        if (!parameter.name.empty())
            _conditionNames.emplace_back(parameter.name, parameters.back());
    }
    auto type = typeFrom(*node.result);
    _conditionNames.resize(outside);
    for (auto const parameter: parameters | std::views::reverse)
        type = _unifier.function(parameter, type);
    return type;
}

TermId Inferrer::visit(syntax::TypeExpr const& /*type*/, syntax::ConditionedType const& node)
{
    auto const type = typeFrom(*node.base);
    if (_typeUse == TypeUse::Check)
        checkCondition(*node.condition, "self", type);
    return type;
}

TermId Inferrer::visit(syntax::TypeExpr const& /*type*/, syntax::ErrorType const& /*node*/)
{
    return _unifier.any();
}

// }}}

} // namespace endo::frontend
