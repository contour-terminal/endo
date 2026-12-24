// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <utility>

#include <frontend/check/Lowerer.hpp>
#include <frontend/syntax/Table.hpp>

/// Options and results: which case one is, and what leaves a function or `try`.
namespace endo::frontend
{

using typedtree::Primitive;

namespace
{
    /// `.isSome` and the like.
    struct CaseTest
    {
        std::string_view name;
        bool isValue; ///< What it gives for `Some` and `Ok`. It is the opposite for `None` and `Error`.
    };

    constexpr auto CaseTests = std::to_array<CaseTest>({
        { .name = "isSome", .isValue = true },
        { .name = "isNone", .isValue = false },
        { .name = "isOk", .isValue = true },
        { .name = "isError", .isValue = false },
    });
} // namespace

bool Lowerer::isWrapped(TypeId type) const
{
    return typeAs<typedtree::OptionType>(type) != nullptr || typeAs<typedtree::ResultType>(type) != nullptr;
}

std::string_view Lowerer::nameOf(WrappedCase which, bool isOption)
{
    if (which == WrappedCase::Value)
        return isOption ? "Some" : "Ok";
    return isOption ? "None" : "Error";
}

std::optional<TypeId> Lowerer::contentOf(TypeId wrapped, WrappedCase which) const
{
    if (auto const* const result = typeAs<typedtree::ResultType>(wrapped))
        return which == WrappedCase::Value ? result->ok : result->error;
    auto const* const option = typeAs<typedtree::OptionType>(wrapped);
    return option == nullptr || which == WrappedCase::Other ? std::nullopt : std::optional { option->value };
}

PatternId Lowerer::casePattern(TypeId wrapped,
                               WrappedCase which,
                               std::optional<LocalId> local,
                               SourceRange range)
{
    auto parts = std::vector<PatternId> {};
    if (auto const content = contentOf(wrapped, which))
        parts.push_back(local ? bindingOf(*local, range) : wildcardAt(*content, range));
    auto const isOption = typeAs<typedtree::OptionType>(wrapped) != nullptr;
    return addPattern(
        typedtree::CasePattern { std::string { nameOf(which, isOption) } }, wrapped, range, std::move(parts));
}

bool Lowerer::isCaseTest(std::string_view name)
{
    return syntax::findRow(CaseTests, name, &CaseTest::name) != nullptr;
}

ExprId Lowerer::caseTest(ExprId value, std::string_view name, SourceRange range)
{
    auto const wrapped = _tree.expr(value).type;
    auto const truth = primitive(Primitive::Bool);
    auto const isValue = syntax::findRow(CaseTests, name, &CaseTest::name)->isValue;
    auto arms = std::vector<typedtree::Arm> {};
    for (auto const which: { WrappedCase::Value, WrappedCase::Other })
    {
        auto const pattern = casePattern(wrapped, which, {}, range);
        auto const answer = (which == WrappedCase::Value) == isValue;
        arms.push_back(
            { .pattern = pattern, .guard = {}, .body = add(typedtree::BoolExpr { answer }, truth, range) });
    }
    return add(typedtree::MatchExpr { std::move(arms) }, truth, range, { value });
}

// {{{ Leaving early

ExprId Lowerer::valueOrExit(ExprId wrapped, SourceRange range)
{
    auto const type = _tree.expr(wrapped).type;
    // Something that is not supported stands for a value of another type. It has been reported.
    if (!isWrapped(type))
        return wrapped;
    // A script can end with any option or result.
    auto const exit = _body.exits.empty() ? Exit { .target = {}, .type = type } : _body.exits.back();
    auto const isOption = typeAs<typedtree::OptionType>(type) != nullptr;
    auto const content = *contentOf(type, WrappedCase::Value);

    auto const value = newLocal(content);
    auto const isValue = casePattern(type, WrappedCase::Value, value, range);
    auto const errorType = contentOf(type, WrappedCase::Other);
    auto const error = errorType ? std::optional { newLocal(*errorType) } : std::nullopt;
    auto const isOther = casePattern(type, WrappedCase::Other, error, range);
    auto parts = std::vector<ExprId> {};
    if (error)
        parts.push_back(localAt(*error, range));
    // Only the type of the value can differ from that of the exit, so it is built anew.
    auto const leaving = add(typedtree::CaseExpr { std::string { nameOf(WrappedCase::Other, isOption) } },
                             exit.type,
                             range,
                             std::move(parts));
    auto const left = [&] {
        if (exit.promises == nullptr)
            return add(typedtree::ExitWithExpr { exit.target }, content, range, { leaving });
        auto const result = newLocal(exit.type);
        auto statements = std::vector { add(
            typedtree::LetExpr { .local = result, .name = "result" }, _unit, range, { leaving }) };
        addPromises(statements, *exit.promises, result);
        statements.push_back(
            add(typedtree::ExitWithExpr { exit.target }, content, range, { localAt(result, range) }));
        return add(typedtree::BlockExpr {}, content, range, std::move(statements));
    }();
    return add(typedtree::MatchExpr { {
                   { .pattern = isValue, .guard = {}, .body = localAt(value, range) },
                   { .pattern = isOther, .guard = {}, .body = left },
               } },
               content,
               range,
               { wrapped });
}

ExprId Lowerer::visit(syntax::Expr const& expr, syntax::TryWith const& node, Position position)
{
    auto const target = typedtree::TryId { _body.tryCount++ };
    auto const handled = typeOf(*node.arms.front().pattern);
    auto const body = within({ .target = target, .type = handled }, [&] {
        auto const value = lower(*node.body);
        // An option or result is what is tried, not what the `try` gives.
        return isWrapped(_tree.expr(value).type) ? valueOrExit(value, node.body->range) : value;
    });
    auto arms = armsOf(node.arms, position);
    return add(typedtree::TryWithExpr { .number = target, .catches = handled, .arms = std::move(arms) },
               typeOf(expr),
               expr.range,
               { body });
}

ExprId Lowerer::visit(syntax::Expr const& expr, syntax::TryFinally const& node, Position /*position*/)
{
    auto const body = lower(*node.body);
    auto const cleanup = lower(*node.cleanup);
    return add(typedtree::TryFinallyExpr {}, typeOf(expr), expr.range, { body, cleanup });
}

// }}}
// {{{ `?.`

ExprId Lowerer::optionalField(syntax::Expr const& expr, syntax::Field const& node, Position position)
{
    auto const wrapped = lower(*node.base);
    auto const optionType = _tree.expr(wrapped).type;
    auto const type = typeOf(expr);
    if (!isWrapped(optionType) || !isWrapped(type))
        return wrapped;
    auto const base = *contentOf(optionType, WrappedCase::Value);
    // An option is not wrapped once more.
    auto const isOption = isOptionMember(expr, node, base);
    auto const fieldType = isOption ? type : *contentOf(type, WrappedCase::Value);

    auto const local = newLocal(base);
    auto const isValue = casePattern(optionType, WrappedCase::Value, local, expr.range);
    auto const isOther = casePattern(optionType, WrappedCase::Other, {}, expr.range);
    auto const value = localAt(local, expr.range);
    auto read = ExprId {};
    if (auto const known = _file.members.find(expr.id); known != _file.members.end())
    {
        auto application = functionOf(expr, known->second, value);
        application.type = fieldType;
        read = finish(std::move(application), fieldType, expr.range, isOption ? position : Position::Inner);
    }
    else
    {
        read = member(value, node.name, fieldType, expr.range);
    }
    if (!isOption)
        read = add(typedtree::CaseExpr { "Some" }, type, expr.range, { read });
    auto const nothing = add(typedtree::CaseExpr { "None" }, type, expr.range);
    return add(typedtree::MatchExpr { {
                   { .pattern = isValue, .guard = {}, .body = read },
                   { .pattern = isOther, .guard = {}, .body = nothing },
               } },
               type,
               expr.range,
               { wrapped });
}

bool Lowerer::isOptionMember(syntax::Expr const& expr, syntax::Field const& node, TypeId base)
{
    auto const isOption = [&](TypeId type) {
        return typeAs<typedtree::OptionType>(type) != nullptr;
    };
    if (auto const known = _file.members.find(expr.id); known != _file.members.end())
    {
        auto const& [function, receiver] = known->second;
        auto const type = instantiated(declaredTypeOf(function), typeArgumentsOf(expr.id));
        // One with more parameters gives a function.
        return receiver == 0 && isOption(resultOf(type, 1));
    }
    if (auto const* const reference = typeAs<typedtree::RefType>(base))
        return isOption(reference->value);
    if (auto const* const tuple = typeAs<typedtree::TupleType>(base))
        return isOption(tuple->elements.at(tupleIndex(node.name)));
    auto const* const named = typeAs<typedtree::NamedType>(base);
    if (named == nullptr)
        return false; // `.isSome` and the like.
    auto const arguments = named->arguments;
    auto const* const declaration = _tree.findTypeDecl(named->module, named->name);
    if (declaration == nullptr)
        return false;
    auto const* const record = std::get_if<typedtree::RecordDecl>(&declaration->definition);
    auto const* const cases = std::get_if<typedtree::UnionDecl>(&declaration->definition);
    if (record == nullptr && (cases == nullptr || cases->cases.empty()))
        return false;
    auto const& fields = record != nullptr ? record->fields : cases->cases.front().fields;
    auto const field = std::ranges::find(fields, node.name, &typedtree::Field::name);
    return field != fields.end() && isOption(instantiated(field->type, arguments));
}

TypeId Lowerer::declaredTypeOf(Target const& function)
{
    if (auto const* const own = std::get_if<TopLevelRef>(&function))
        return _file.typeOf.at(_file.resolved.bindings.at(std::to_underlying(own->binding)).node);
    if (auto const* const import = std::get_if<ImportRef>(&function))
        if (auto const* const used = _uses.import(*import))
            return used->type;
    auto const* const builtin = std::get_if<BuiltinRef>(&function);
    if (builtin != nullptr)
        return _uses.function(builtin->name).type;
    internalError({}, "a function has no type");
    return _unit;
}

TypeId Lowerer::instantiated(TypeId type, std::span<TypeId const> arguments)
{
    auto variables = std::map<uint32_t, TypeId> {};
    for (auto const argument: arguments)
        variables.emplace(static_cast<uint32_t>(variables.size()), argument);
    auto outside =
        std::exchange(_body.replacement, Replacement { .variables = std::move(variables), .types = {} });
    auto const result = replaced(type);
    _body.replacement = std::move(outside);
    return result;
}

// }}}

} // namespace endo::frontend
