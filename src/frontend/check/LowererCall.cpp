// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <iterator>
#include <ranges>
#include <tuple>
#include <utility>
#include <variant>

#include <frontend/check/CallArguments.hpp>
#include <frontend/check/Lowerer.hpp>

/// Calls, and functions with fewer or more arguments than they have parameters.
namespace endo::frontend
{

namespace
{
    template <typename... Visitors>
    struct Overloaded: Visitors...
    {
        using Visitors::operator()...;
    };

    [[nodiscard]] syntax::Expr const& withoutParentheses(syntax::Expr const& expr)
    {
        auto const* inner = &expr;
        while (auto const* const paren = std::get_if<syntax::Paren>(&inner->node))
            inner = paren->inner.get();
        return *inner;
    }

    /// @return The range, longer if another one ends behind it.
    [[nodiscard]] SourceRange extended(SourceRange range, SourceRange other)
    {
        if (std::tie(other.endLine, other.endColumn) > std::tie(range.endLine, range.endColumn))
        {
            range.endLine = other.endLine;
            range.endColumn = other.endColumn;
        }
        return range;
    }
} // namespace

ExprId Lowerer::visit(syntax::Expr const& expr, syntax::Call const& /*node*/, Position position)
{
    if (auto const value = _oldValues.find(expr.id); value != _oldValues.end())
        return localAt(value->second, expr.range);
    return finish(applicationOf(expr), typeOf(expr), expr.range, position);
}

// {{{ What is called

Lowerer::Application Lowerer::applicationOf(syntax::Expr const& expr)
{
    auto const& inner = withoutParentheses(expr);
    auto const* const call = std::get_if<syntax::Call>(&inner.node);
    if (call == nullptr)
        return functionOf(inner);

    auto application = functionOf(*call->callee);
    // Only the name itself takes a list as single arguments, as the inference has it.
    if (targetOf(call->callee->id) == nullptr)
        application.fixedArguments.reset();
    auto const arguments = argumentsOf(*call, application.fixedArguments);
    auto const hasRest = application.fixedArguments && arguments.size() >= *application.fixedArguments;
    auto const fixed = hasRest ? arguments.first(*application.fixedArguments) : arguments;
    for (auto const& argument: fixed)
        give(application, lowerPart(*argument));
    if (!hasRest)
        return application;

    // The others, maybe none, are the elements of one list.
    auto const rest = arguments.subspan(fixed.size());
    auto list = resultOf(application.type, fixed.size());
    if (auto const* const function = typeAs<typedtree::FunctionType>(list))
        list = function->parameter;
    auto const range = rest.empty() ? inner.range : extended(rest.front()->range, rest.back()->range);
    give(application, add(typedtree::ListExpr {}, list, range, lowerAll(rest)));
    return application;
}

void Lowerer::give(Application& application, ExprId argument)
{
    // The first slot of an indirect call is that of the function.
    auto slot = application.next + (application.kind == CallKind::Indirect ? 1 : 0);
    if (application.receiver && slot >= *application.receiver)
        ++slot;
    ++application.next;
    application.given.push_back({ .value = argument, .slot = slot });
}

Lowerer::Application Lowerer::applicationOfValue(ExprId value)
{
    auto const& expr = _tree.expr(value);
    auto result = Application { .kind = CallKind::Indirect, .type = expr.type, .range = expr.range };
    result.given.push_back({ .value = value, .slot = 0 });
    return result;
}

Lowerer::Application Lowerer::functionOf(syntax::Expr const& expr)
{
    auto const& inner = withoutParentheses(expr);
    if (auto const* const target = targetOf(inner.id))
        return functionOf(inner, *target);
    auto const member = _file.members.find(inner.id);
    auto const* const field = std::get_if<syntax::Field>(&inner.node);
    if (member == _file.members.end() || field == nullptr || field->access == syntax::FieldAccess::Optional)
        // A name without a target has an error, so it stands for nothing.
        return applicationOfValue(std::holds_alternative<syntax::Name>(inner.node) ? unitAt(inner.range)
                                                                                   : lower(inner));

    // The value in front of the `.` is one of the arguments.
    auto const value = lower(*field->base);
    return functionOf(inner, member->second, value);
}

Lowerer::Application Lowerer::functionOf(syntax::Expr const& expr, MemberUse const& member, ExprId value)
{
    auto result = functionOf(expr, member.function);
    result.receiver = member.receiver;
    result.given.push_back({ .value = value, .slot = member.receiver });
    return result;
}

Lowerer::Application Lowerer::functionOf(syntax::Expr const& expr, Target const& target)
{
    if (isProperty(target, syntax::AccessorKind::Get))
        return applicationOfValue(readProperty(expr, target, Position::Inner));
    auto const type = typeOf(expr);
    auto const known = [&](CallKind kind, std::size_t arity) {
        return Application { .kind = kind, .arity = arity, .type = type, .range = expr.range };
    };
    auto const unknown = [&](std::string_view what) {
        return applicationOfValue(lost(expr.range, what));
    };
    auto const typeWithCondition = [&](CallKind kind, TypeRef const& ref) {
        auto const condition = conditionOf(ref.module, ref.name);
        if (!condition)
        {
            if (kind == CallKind::Try)
                return unknown(not_lowered::TryToMake);
            return known(conditionFunction(ref.module, ref.name) ? CallKind::Later : CallKind::Same, 1);
        }
        // One that is still in the type itself, such as that of the content of an option, is not checked.
        auto const* const others =
            findConditions({ .module = ref.module.empty() ? _declarations.ownModule() : ref.module,
                             .name = ref.name,
                             .arguments = {} });
        if (others != nullptr && !others->empty())
            leaveOut({ typedtree::ClauseKind::Where });
        auto result = known(kind, 1);
        result.target = *condition;
        result.typeArguments = typeArgumentsOf(expr.id);
        return result;
    };
    return std::visit(
        Overloaded {
            [&](LocalRef const& ref) {
                auto local = std::optional<LocalId> {};
                if (auto const generic = _body.generics.find(ref.local); generic != _body.generics.end())
                    local = copyFor(expr, generic->second);
                else if (auto const name = _body.names.find(ref.local); name != _body.names.end())
                    local = name->second;
                if (!local)
                    return applicationOfValue(unitAt(expr.range));
                auto result = applicationOfValue(localAt(*local, expr.range));
                result.fixedArguments = _body.locals.at(std::to_underlying(*local)).fixedArguments;
                if (auto const needs = _body.functionNeeds.find(*local); needs != _body.functionNeeds.end())
                {
                    result.needs = needs->second;
                    // As a value, or with fewer arguments, it becomes a `fun` that checks the condition.
                    result.arity = needs->second.arity + 1;
                }
                return result;
            },
            [&](TopLevelRef const& ref) {
                auto const& info = _topLevel.at(std::to_underlying(ref.binding));
                if (info.arity == 0)
                    return applicationOfValue(
                        withKnown(add(typedtree::TopLevelExpr { .target = ref,
                                                                .typeArguments = typeArgumentsOf(expr.id) },
                                      type,
                                      expr.range),
                                  info));
                auto result = known(CallKind::Direct, info.arity);
                result.target = ref;
                result.typeArguments = typeArgumentsOf(expr.id);
                result.fixedArguments = info.fixedArguments;
                return result;
            },
            [&](BuiltinRef const& ref) {
                if (ref.name == "ref")
                    return known(CallKind::NewRef, 1);
                if (auto const* const shell = findShellProperty(ref.name))
                    return applicationOfValue(property(*shell, type, std::nullopt, expr.range));
                auto const& used = _uses.function(ref.name);
                if (used.arity == 0)
                    return applicationOfValue(add(
                        typedtree::BuiltinExpr { .target = ref, .typeArguments = typeArgumentsOf(expr.id) },
                        type,
                        expr.range));
                auto result = known(used.marks.empty() ? CallKind::Direct : CallKind::Marked, used.arity);
                result.target = ref;
                result.typeArguments = typeArgumentsOf(expr.id);
                return result;
            },
            [&](TypeRef const& ref) {
                if (ref.module == BuiltinModule)
                    return known(CallKind::Convert, 1);
                return typeWithCondition(CallKind::Checked, ref);
            },
            [&](ImportRef const& ref) {
                auto const* const used = _uses.import(ref);
                if (used == nullptr)
                    return unknown(not_lowered::LargeTypes);
                if (used->arity == 0)
                {
                    auto const value = add(
                        typedtree::ImportExpr { .target = ref, .typeArguments = typeArgumentsOf(expr.id) },
                        type,
                        expr.range);
                    // Each assignment to a variable of an earlier line has looked at its condition.
                    return applicationOfValue(
                        knownValue(value, conditionOf(ref.module, typedtree::conditionOfVariable(ref.name))));
                }
                auto result = known(CallKind::Direct, used->arity);
                result.target = ref;
                result.typeArguments = typeArgumentsOf(expr.id);
                result.fixedArguments =
                    _declarations.findModule(ref.module)->values.at(ref.name).fixedArguments;
                return result;
            },
            [&](CaseRef const& ref) {
                auto const count = _declarations.partCountOf(ref);
                if (count == 0)
                {
                    leaveOutConditionOf(type, ref.name);
                    return applicationOfValue(
                        checkedNew(add(typedtree::CaseExpr { ref.name }, type, expr.range)));
                }
                auto result = known(CallKind::Case, 1);
                result.caseName = ref.name;
                result.caseParts = count;
                return result;
            },
            [&](TryRef const& ref) { return typeWithCondition(CallKind::Try, ref.type); },
            // Only conditions have it, and these are not lowered.
            [&](ConditionRef const& /*ref*/) { return applicationOfValue(unitAt(expr.range)); },
        },
        target);
}

// }}}
// {{{ Calls

ExprId Lowerer::finish(Application application, TypeId type, SourceRange range, Position position)
{
    if (auto const lent = takeLent(application.given); !lent.empty())
        return withLent(lent, finish(std::move(application), type, range, Position::Inner));
    auto values = std::vector<ExprId*> {};
    for (auto& given: application.given)
        values.push_back(&given.value);
    auto safe = Protected {};
    protect(values, safe);
    if (!safe.before.empty())
        return behind(std::move(safe), finish(std::move(application), type, range, Position::Inner));
    auto before = std::vector<ExprId> {};
    keepOrder(application.given, before);

    auto const count = application.given.size();
    auto slots = application.arity;
    for (auto const& given: application.given)
        slots = std::max(slots, given.slot + 1);
    auto arguments = std::vector<std::optional<ExprId>>(slots);
    for (auto const& given: application.given)
        arguments[given.slot] = given.value;
    auto const missing = std::ranges::find_if_not(arguments, &std::optional<ExprId>::has_value);
    auto const areFirst = std::cmp_equal(std::ranges::distance(arguments.begin(), missing), count);

    if (areFirst && (count >= application.arity || application.kind == CallKind::Direct))
    {
        auto all = std::vector<ExprId> {};
        for (auto const& argument: arguments | std::views::take(count))
            all.push_back(*argument);
        return behind(std::move(before), call(application, std::move(all), type, range, position));
    }
    auto const function = expand(application, arguments, type, range, before);
    return behind(std::move(before), function);
}

ExprId Lowerer::call(Application const& application,
                     std::vector<ExprId> arguments,
                     TypeId type,
                     SourceRange range,
                     Position position)
{
    if (application.kind == CallKind::Indirect && application.needs)
        return checkedCall(*application.needs, std::move(arguments), type, range, position);
    if (application.kind == CallKind::Indirect)
        return arguments.size() == 1
                   ? arguments.front()
                   : add(typedtree::CallIndirectExpr { position }, type, range, std::move(arguments));
    if (arguments.empty())
    {
        // Only a known function without marks comes here.
        auto const value = Overloaded {
            [&](TopLevelRef const& ref) -> typedtree::ExprKind {
                return typedtree::TopLevelExpr { .target = ref, .typeArguments = application.typeArguments };
            },
            [&](BuiltinRef const& ref) -> typedtree::ExprKind {
                return typedtree::BuiltinExpr { .target = ref, .typeArguments = application.typeArguments };
            },
            [&](ImportRef const& ref) -> typedtree::ExprKind {
                return typedtree::ImportExpr { .target = ref, .typeArguments = application.typeArguments };
            },
        };
        return add(std::visit(value, application.target), type, range);
    }
    if (arguments.size() < application.arity)
        return add(typedtree::PartialExpr { .target = application.target,
                                            .typeArguments = application.typeArguments },
                   type,
                   range,
                   std::move(arguments));
    if (arguments.size() == application.arity)
        return fullCall(application, std::move(arguments), type, range, position);

    // The other arguments are for the function that the call gives.
    auto const own = std::span { arguments }.first(application.arity);
    auto const ownRange = extended(application.range, _tree.expr(own.back()).range);
    auto const parameters = application.arity - (application.receiver ? 1 : 0);
    auto children = std::vector { fullCall(application,
                                           { own.begin(), own.end() },
                                           resultOf(application.type, parameters),
                                           ownRange,
                                           Position::Inner) };
    std::ranges::copy(arguments | std::views::drop(application.arity), std::back_inserter(children));
    return add(typedtree::CallIndirectExpr { position }, type, range, std::move(children));
}

ExprId Lowerer::fullCall(Application const& application,
                         std::vector<ExprId> arguments,
                         TypeId type,
                         SourceRange range,
                         Position position)
{
    switch (application.kind)
    {
        case CallKind::Direct: relyOnCallee(application.target, arguments); break;
        case CallKind::Marked: break;
        case CallKind::NewRef: return add(typedtree::NewRefExpr {}, type, range, std::move(arguments));
        case CallKind::Convert: return add(typedtree::ConvertExpr {}, type, range, std::move(arguments));
        case CallKind::Case: return makeCase(application, arguments.front(), type, range);
        case CallKind::Same:
            // Whether the value fulfils the condition is not checked.
            leaveOut({ typedtree::ClauseKind::Where });
            return arguments.front();
        case CallKind::Later: return arguments.front();
        case CallKind::Checked:
            return checkedValue(arguments.front(), application.target, application.typeArguments, range);
        case CallKind::Try: return tryToMake(application, arguments.front(), type, range);
        case CallKind::Indirect:
            return application.needs
                       ? checkedCall(*application.needs, std::move(arguments), type, range, position)
                       : arguments.front();
    }
    return add(typedtree::CallDirectExpr { .target = application.target,
                                           .typeArguments = application.typeArguments,
                                           .position = position },
               type,
               range,
               std::move(arguments));
}

ExprId Lowerer::tryToMake(Application const& application, ExprId argument, TypeId type, SourceRange range)
{
    auto const local = newLocal(_tree.expr(argument).type);
    auto const let = add(typedtree::LetExpr { .local = local, .name = {} }, _unit, range, { argument });
    auto const holds = fulfils(localAt(local, range), application.target, application.typeArguments, range);
    auto const some = add(typedtree::CaseExpr { "Some" }, type, range, { localAt(local, range) });
    auto const none = add(typedtree::CaseExpr { "None" }, type, range);
    auto const result = add(typedtree::IfExpr {}, type, range, { holds, some, none });
    return add(typedtree::BlockExpr {}, type, range, { let, result });
}

ExprId Lowerer::makeCase(Application const& application, ExprId argument, TypeId type, SourceRange range)
{
    leaveOutConditionOf(type, application.caseName);
    auto const make = [&](std::vector<ExprId> parts) {
        return checkedNew(add(typedtree::CaseExpr { application.caseName }, type, range, std::move(parts)));
    };
    if (application.caseParts == 1)
        return make({ argument });
    // The parts of a tuple that is written there need no tuple.
    if (std::holds_alternative<typedtree::TupleExpr>(_tree.expr(argument).kind))
        return make(std::vector { _tree.expr(argument).children });
    auto const tuple = _tree.expr(argument).type;
    auto const place = _tree.expr(argument).range;
    auto patterns = std::vector<PatternId> {};
    auto parts = std::vector<ExprId> {};
    for (auto const element: std::vector { typeAs<typedtree::TupleType>(tuple)->elements })
    {
        auto const local = newLocal(element);
        patterns.push_back(bindingOf(local, place));
        parts.push_back(localAt(local, place));
    }
    auto const pattern = addPattern(typedtree::TuplePattern {}, tuple, place, std::move(patterns));
    return takeApart(argument, pattern, make(std::move(parts)), range);
}

ExprId Lowerer::expand(Application const& application,
                       std::vector<std::optional<ExprId>> arguments,
                       TypeId type,
                       SourceRange range,
                       std::vector<ExprId>& before)
{
    // What is given is computed now, not when the lambda is called.
    for (auto& argument: arguments)
        if (argument)
            computeBefore(*argument, before);
    return lambda(type, range, [&] {
        auto params = std::vector<typedtree::Param> {};
        auto all = std::vector<ExprId> {};
        auto rest = type;
        for (auto const& argument: arguments)
        {
            if (argument)
            {
                noteUses(*argument);
                all.push_back(*argument);
                continue;
            }
            auto const* const function = typeAs<typedtree::FunctionType>(rest);
            auto const parameter = function == nullptr ? _unit : function->parameter;
            rest = resultOf(rest, 1);
            params.push_back({ .local = newLocal(parameter), .name = {}, .type = parameter });
            all.push_back(localAt(params.back().local, range));
        }
        auto const result = fullCall(application, std::move(all), rest, range, Position::Tail);
        return std::pair { std::move(params), result };
    });
}

ExprId Lowerer::toText(ExprId value, SourceRange range, Position position)
{
    auto const type = _tree.expr(value).type;
    if (isText(type))
        return value;
    return callBuiltin("toText", { type }, { value }, primitive(typedtree::Primitive::Str), range, position);
}

ExprId Lowerer::callBuiltin(CalledFunction function,
                            std::vector<TypeId> typeArguments,
                            std::vector<ExprId> arguments,
                            TypeId type,
                            SourceRange range,
                            Position position)
{
    auto const& used = _uses.function(function.name());
    return add(typedtree::CallDirectExpr { .target = typedtree::toTarget(used.target),
                                           .typeArguments = std::move(typeArguments),
                                           .position = position },
               type,
               range,
               std::move(arguments));
}

// }}}
// {{{ When things are computed

std::optional<std::vector<LocalId>> Lowerer::usesOfConstant(ExprId expr) const
{
    using Uses = std::optional<std::vector<LocalId>>;
    auto const& known = _tree.expr(expr);
    auto const nothing = [] {
        return Uses { std::vector<LocalId> {} };
    };
    return std::visit(
        Overloaded {
            [&](typedtree::IntExpr const& /*node*/) { return nothing(); },
            [&](typedtree::FloatExpr const& /*node*/) { return nothing(); },
            [&](typedtree::StringExpr const& /*node*/) { return nothing(); },
            [&](typedtree::BoolExpr const& /*node*/) { return nothing(); },
            [&](typedtree::UnitExpr const& /*node*/) { return nothing(); },
            [&](typedtree::BuiltinExpr const& /*node*/) { return nothing(); },
            [&](typedtree::TopLevelExpr const& node) {
                return _topLevel.at(std::to_underlying(node.target.binding)).isMutable ? Uses {} : nothing();
            },
            [&](typedtree::ImportExpr const& node) {
                // A value of another module can be mutable there.
                return _tree.findUsedFunction(node.target)->arity == 0 ? Uses {} : nothing();
            },
            [&](typedtree::LocalExpr const& node) {
                return _body.locals.at(std::to_underlying(node.local)).isMutable
                           ? Uses {}
                           : Uses { std::vector { node.local } };
            },
            [&](typedtree::CaseExpr const& /*node*/) { return known.children.empty() ? nothing() : Uses {}; },
            [&](typedtree::LambdaExpr const& node) { return Uses { node.captures }; },
            [&](typedtree::PartialExpr const& /*node*/) {
                auto all = nothing();
                for (auto const child: known.children)
                {
                    auto const uses = usesOfConstant(child);
                    if (!uses)
                        return Uses {};
                    std::ranges::copy(*uses, std::back_inserter(*all));
                }
                return all;
            },
            [&](auto const& /*node*/) { return Uses {}; },
        },
        known.kind);
}

void Lowerer::noteUses(ExprId expr)
{
    if (auto const uses = usesOfConstant(expr))
        std::ranges::for_each(*uses, [&](LocalId local) { noteUse(local); });
}

void Lowerer::computeBefore(ExprId& expr, std::vector<ExprId>& before)
{
    if (usesOfConstant(expr))
        return;
    auto const type = _tree.expr(expr).type;
    auto const range = _tree.expr(expr).range;
    auto const local = newLocal(type);
    before.push_back(add(typedtree::LetExpr { .local = local, .name = {} }, _unit, range, { expr }));
    expr = localAt(local, range);
}

void Lowerer::keepOrder(std::span<Given> given, std::vector<ExprId>& before)
{
    // One has to move if another one that is computed later has a slot in front of it. All in front of it
    // move too, so that they keep their order.
    auto moved = std::size_t { 0 };
    auto firstSlot = std::optional<std::size_t> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, given.size()) | std::views::reverse)
    {
        if (usesOfConstant(given[index].value))
            continue;
        if (firstSlot && *firstSlot < given[index].slot)
        {
            moved = index + 1;
            break;
        }
        firstSlot = std::min(firstSlot.value_or(given[index].slot), given[index].slot);
    }
    for (auto& each: given.first(moved))
        computeBefore(each.value, before);
}

ExprId Lowerer::behind(std::vector<ExprId> before, ExprId last)
{
    if (before.empty())
        return last;
    auto const type = _tree.expr(last).type;
    auto const range = _tree.expr(last).range;
    before.push_back(last);
    return add(typedtree::BlockExpr {}, type, range, std::move(before));
}

// }}}

} // namespace endo::frontend
