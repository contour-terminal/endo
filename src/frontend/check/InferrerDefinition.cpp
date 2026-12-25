// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <ranges>
#include <string>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/check/Inferrer.hpp>
#include <frontend/syntax/Table.hpp>

/// Definitions, and types as written.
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
    // The parser reports any other pattern.
    if (auto const* const name = std::get_if<syntax::NamePattern>(&pattern.node))
        _errors.report(pattern.range,
                       std::format("'{}' is not a function", name->name),
                       "define it before the 'let rec'");
}

void Inferrer::visit(syntax::Stmt const& /*statement*/, syntax::Let const& let)
{
    auto const firstNumber = _unifier.numberCount();
    auto const firstOpenUse = _openUses.size();
    ++_level;
    // One for the whole group, so that 'a is the same type in all of its definitions.
    _tickNames.push_back({ .level = _level, .types = {}, .values = {} });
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
            {
                define(binding.target->id,
                       { .scheme = { .type = head.type, .variables = {} },
                         .fixedArguments = head.fixedArguments,
                         .open = binding.target->id });
            }
        }
    for (auto const& [binding, head]: std::views::zip(let.bindings, heads))
        inferBody(binding, head, ResultChoice::Free);
    _tickNames.pop_back();
    --_level;
    _unifier.settleNumbers(firstNumber, _level);

    // What has one type only comes first: a type that it shares with a function is not generic there.
    for (auto const isGenericNext: { false, true })
        for (auto const& [binding, head]: std::views::zip(let.bindings, heads))
            if (isGeneric(let, binding) == isGenericNext)
                finish(let, binding, head);
    if (let.recursion == syntax::Recursion::Recursive)
        closeUses(let, firstOpenUse);
}

void Inferrer::closeUses(syntax::Let const& let, std::size_t firstOpenUse)
{
    auto own = std::unordered_set<syntax::NodeId> {};
    for (auto const& binding: let.bindings)
        own.insert(binding.target->id);
    auto const isOwn = [&](OpenUse const& openUse) {
        if (!own.contains(openUse.definition))
            return false; // Of a group further out, which is not finished.
        if (auto const& scheme = _result.definitions.at(openUse.definition); !scheme.variables.empty())
            _result.typeArguments.insert_or_assign(openUse.node, scheme.variables);
        return true;
    };
    auto const first = std::ranges::next(_openUses.begin(), static_cast<std::ptrdiff_t>(firstOpenUse));
    _openUses.erase(std::remove_if(first, _openUses.end(), isOwn), _openUses.end());
}

Inferrer::Head Inferrer::headOf(syntax::Binding const& binding)
{
    auto head = Head {};
    auto const* const target = targetOf(binding.target->id);
    auto const* const topLevel = target == nullptr ? nullptr : std::get_if<TopLevelRef>(target);
    if (topLevel != nullptr
        && _file.bindings[std::to_underlying(topLevel->binding)].kind != BindingKind::Value)
        head.locals.emplace();
    swapLocals(head);
    for (auto const& parameter: binding.parameters)
    {
        if (parameter.kind == syntax::ParameterKind::Variadic)
            head.fixedArguments = static_cast<uint32_t>(head.parameters.size());
        head.parameters.push_back(parameterType(parameter));
        bind(*parameter.pattern, head.parameters.back(), mutabilityOf(parameter));
    }
    head.result = typeOr(binding.type, fresh());
    head.type = head.result;
    for (auto const& [written, parameter]:
         std::views::zip(binding.parameters, head.parameters) | std::views::reverse)
        head.type = _unifier.function(parameter, head.type, written.passing);
    swapLocals(head);
    return head;
}

void Inferrer::swapLocals(Head& head)
{
    if (head.locals)
        std::swap(_locals, *head.locals);
}

void Inferrer::inferBody(syntax::Binding const& binding, Head& head, ResultChoice choice)
{
    swapLocals(head);
    // The clauses of a definition that is a `fun` as a whole can only mention what is around it.
    checkClauses(binding.clauses, head.result);
    if (binding.purpose == syntax::BindingPurpose::Condition)
    {
        checkCondition(*binding.body);
    }
    else if (binding.purpose == syntax::BindingPurpose::Value)
    {
        ++_conditions;
        within({ .kind = ExitKind::Nothing, .name = "a type" }, [&] { check(*binding.body, head.result); });
        --_conditions;
    }
    else if (binding.parameters.empty())
    {
        check(*binding.body, head.result);
    }
    else
    {
        within({ .kind = ExitKind::Function, .type = head.result, .choice = choice },
               [&] { check(*binding.body, head.result); });
    }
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
    if (let.visibility == syntax::Visibility::Exported && binding.parameters.empty())
        checkExported(*binding.target, head.type);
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

TermId Inferrer::withoutTickNames(SourceRange range, TermId type)
{
    auto const parts = _unifier.partsFirst(type);
    auto const ownVariable = std::ranges::find_if(parts, [&](TermId part) {
        return _unifier.kind(part) == TermKind::Rigid && _unifier.state(part).level > _level;
    });
    if (ownVariable == parts.end())
        return type;
    _errors.report(range,
                   std::format("only functions and literals can have the type variable '{}",
                               _unifier.state(*ownVariable).name),
                   "write a type in its place, such as i64");
    _result.reported.insert(*ownVariable);
    return _unifier.any();
}

void Inferrer::finishValue(syntax::Let const& let, syntax::Pattern const& pattern, TermId type)
{
    type = withoutTickNames(pattern.range, type);
    _unifier.moveOut(type, _level);
    if (let.kind == syntax::LetKind::Use || let.kind == syntax::LetKind::Manual)
        checkClosable(let, pattern, type);

    auto const* const target = targetOf(pattern.id);
    auto const isTopLevel = target != nullptr && std::holds_alternative<TopLevelRef>(*target);
    if (let.kind == syntax::LetKind::Mutable && isTopLevel && !_unifier.limit(type, TypeLimit::FunctionFree))
    {
        _errors.report(pattern.range, "a 'let mut' at the top level cannot hold a function");
        type = _unifier.any();
    }
    bind(pattern, type, let.kind == syntax::LetKind::Mutable ? Mutability::Mutable : Mutability::Fixed);
}

Inferrer::Mutability Inferrer::mutabilityOf(syntax::Parameter const& parameter) noexcept
{
    return parameter.passing == syntax::Passing::Change ? Mutability::Mutable : Mutability::Fixed;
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
    auto const* const target = targetOf(type.id);
    auto const* const name = target == nullptr ? nullptr : std::get_if<TypeRef>(target);
    auto const typeName =
        name == nullptr ? TypeName {} : TypeName { .module = name->module, .name = name->name };
    auto const* const parameters = _declared.parametersOf(typeName);
    auto arguments = std::vector<TermId> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, node.arguments.size()))
    {
        if (parameters != nullptr && index < parameters->size() && (*parameters)[index])
            checkValueArgument(*node.arguments[index], *(*parameters)[index]);
        else
            arguments.push_back(typeFrom(*node.arguments[index]));
    }
    if (name == nullptr)
        return _unifier.any(); // The name has been reported.
    auto const isBuiltin = name->module == BuiltinModule;
    if (!isBuiltin && parameters == nullptr)
        return _unifier.any(); // The declaration has been reported.
    auto const* const constructor =
        !isBuiltin ? nullptr : syntax::findRow(TypeConstructorInfos, name->name, &TypeConstructorInfo::name);
    auto const declaredArity = parameters == nullptr ? std::size_t { 0 } : parameters->size();
    auto const arity = constructor == nullptr ? declaredArity : constructor->arity;
    if (node.arguments.size() != arity)
    {
        if (_typeUse == TypeUse::Check)
            _errors.report(type.range,
                           std::format("the type '{}' needs {} type argument{}, but {} {} given",
                                       toString(typeName),
                                       arity == 0 ? "no" : std::to_string(arity),
                                       arity == 1 ? "" : "s",
                                       node.arguments.size(),
                                       node.arguments.size() == 1 ? "is" : "are"));
        return _unifier.any();
    }
    if (constructor != nullptr && constructor->kind == TermKind::Ref
        && !checkContent(type.range, arguments.front()))
        return _unifier.any();
    if (constructor != nullptr)
        return _unifier.make(constructor->kind, std::move(arguments));
    if (auto const known = !isBuiltin ? std::nullopt : primitiveNamed(name->name))
        return primitive(*known);
    // Its condition is a function with the same type variables, see ValueFulfils.
    if (_typeUse == TypeUse::Check && node.condition == syntax::ValueCondition::Taken)
        _result.typeArguments.insert_or_assign(type.id, arguments);
    return _unifier.named(typeName, std::move(arguments));
}

TermId Inferrer::visit(syntax::TypeExpr const& type, syntax::TickType const& node)
{
    for (auto const& known: _tickNames | std::views::reverse)
    {
        if (auto const variable = known.types.find(node.name); variable != known.types.end())
            return variable->second;
        if (known.values.contains(node.name))
        {
            if (_typeUse == TypeUse::Check)
                _errors.report(type.range,
                               std::format("'{} is a value, and a type is needed here", node.name));
            return _unifier.any();
        }
    }
    if (_typeUse == TypeUse::Declare)
        return _unifier.any(); // The type does not declare it. That is reported when it is looked at again.
    // It belongs to the whole definition, however deep in it the name stands.
    auto& names = _tickNames.back();
    return names.types.emplace(node.name, _unifier.rigid(names.level, node.name)).first->second;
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
    auto parameters = std::vector<TermId> {};
    for (auto const& parameter: node.parameters)
        parameters.push_back(typeFrom(*parameter.type));
    auto type = typeFrom(*node.result);
    for (auto const& [written, parameter]: std::views::zip(node.parameters, parameters) | std::views::reverse)
        type = _unifier.function(parameter, type, written.passing);
    return type;
}

TermId Inferrer::visit(syntax::TypeExpr const& /*type*/, syntax::ConditionedType const& node)
{
    return typeFrom(*node.base);
}

TermId Inferrer::visit(syntax::TypeExpr const& type, syntax::ValueArgument const& /*node*/)
{
    if (_typeUse == TypeUse::Check)
        _errors.report(type.range, "a type is needed here, and this is a value");
    return _unifier.any();
}

void Inferrer::inCondition(std::function<void()> const& work)
{
    ++_conditions;
    ++_clauses;
    within({ .kind = ExitKind::Nothing, .name = "a condition" }, work);
    --_clauses;
    --_conditions;
}

void Inferrer::checkCondition(syntax::Expr const& condition)
{
    inCondition([&] { check(condition, primitive(Primitive::Bool)); });
}

void Inferrer::checkClauses(syntax::Clauses const& clauses, std::optional<TermId> result)
{
    for (auto const& clause: clauses.conditions)
    {
        if (clause.kind == syntax::ClauseKind::Decreases)
        {
            inCondition([&] { std::ignore = infer(*clause.condition); });
            continue;
        }
        if (clause.kind == syntax::ClauseKind::Ensures && result)
            _clauseResult = Definition { .scheme = { .type = *result, .variables = {} },
                                         .fixedArguments = {},
                                         .open = {} };
        else if (auto const* const parameter = clause.self ? targetOf(*clause.self) : nullptr)
            if (auto const* const known = definitionOf(*parameter))
                _clauseResult = *known;
        checkCondition(*clause.condition);
        _clauseResult.reset();
    }
}

TermId Inferrer::computedType(TermId type)
{
    return _clauses > 0 && isWholeNumber(type) ? primitive(Primitive::BigInt) : type;
}

void Inferrer::checkValueArgument(syntax::TypeExpr const& argument, TermId type)
{
    // That a value meets the condition of its type is not looked at here.
    auto const plain = _aliases.plain(type);
    if (std::holds_alternative<syntax::ErrorType>(argument.node))
        return;
    if (auto const* const value = std::get_if<syntax::ValueArgument>(&argument.node))
    {
        if (_typeUse == TypeUse::Check && value->value != nullptr)
        {
            ++_conditions;
            within({ .kind = ExitKind::Nothing, .name = "a type" }, [&] { check(*value->value, plain); });
            --_conditions;
        }
        return;
    }
    auto const* const parameter = std::get_if<syntax::TickType>(&argument.node);
    auto const has = [&](auto const names) {
        return std::ranges::any_of(
            _tickNames, [&](TickNames const& known) { return (known.*names).contains(parameter->name); });
    };
    if (parameter != nullptr && !has(&TickNames::types))
    {
        // It has the type of the first place where it is used.
        if (!has(&TickNames::values))
            _tickNames.back().values.emplace(parameter->name, type);
        return;
    }
    auto const* const named = std::get_if<syntax::NamedType>(&argument.node);
    auto const* const target = named == nullptr ? nullptr : targetOf(argument.id);
    if (target != nullptr && !std::holds_alternative<TypeRef>(*target))
    {
        // The name of a value, as the `size` in `Vec<i64, size>`.
        auto const* const scheme = _typeUse == TypeUse::Check ? schemeOf(*target) : nullptr;
        if (scheme == nullptr)
            return;
        auto const actual = _unifier.instantiate(*scheme, _level).type;
        if (auto const isSame = _aliases.fit(plain, actual); !isSame)
            _errors.mismatch(argument.range, type, actual, isSame.error());
        return;
    }
    auto const isReported = named != nullptr && target == nullptr;
    if (_typeUse == TypeUse::Check && !isReported)
        _errors.report(argument.range, "a value is needed here, and this is a type");
}

TermId Inferrer::visit(syntax::TypeExpr const& /*type*/, syntax::ErrorType const& /*node*/)
{
    return _unifier.any();
}

// }}}

} // namespace endo::frontend
