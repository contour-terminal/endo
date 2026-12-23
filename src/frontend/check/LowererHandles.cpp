// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <format>
#include <ranges>
#include <string>
#include <utility>
#include <variant>

#include <frontend/check/ClosedResults.hpp>
#include <frontend/check/KeptValues.hpp>
#include <frontend/check/Lowerer.hpp>
#include <frontend/check/ValueParts.hpp>

/// Warnings about values that nothing closes.
namespace endo::frontend
{

namespace
{
    constexpr auto NameIt = std::string_view { "give it a name: an arm closes what it names" };
    constexpr auto TakeApart = std::string_view { "take it apart: an arm closes what it names" };

    /// @return Whether a condition holds for an expression in a part of a program.
    template <typename Part, typename Condition>
    [[nodiscard]] bool anyExpr(Part const& part, Condition const& condition)
    {
        if constexpr (std::is_same_v<Part, syntax::Expr>)
            if (condition(part))
                return true;
        auto isFound = false;
        syntax::forEachChild(part,
                             [&](auto const& child) { isFound = isFound || anyExpr(child, condition); });
        return isFound;
    }

    /// @return What is called by a call, by a pipe, or behind a dot; null if the expression is none of these.
    [[nodiscard]] syntax::Expr const* calleeOf(TypedFile const& file, syntax::Expr const& expr)
    {
        if (auto const* const call = std::get_if<syntax::Call>(&expr.node))
            return call->callee.get();
        if (auto const* const pipe = std::get_if<syntax::Binary>(&expr.node);
            pipe != nullptr && pipe->op == syntax::BinaryOp::Pipe)
            return pipe->right.get();
        return file.members.contains(expr.id) ? &expr : nullptr;
    }

    /// @return The function that an expression names, without the arguments that it has already.
    [[nodiscard]] syntax::Expr const& functionIn(syntax::Expr const& expr)
    {
        auto const* source = &expr;
        while (true)
        {
            if (auto const* const paren = std::get_if<syntax::Paren>(&source->node))
                source = paren->inner.get();
            else if (auto const* const call = std::get_if<syntax::Call>(&source->node))
                source = call->callee.get();
            else
                return *source;
        }
    }
} // namespace

bool Lowerer::makesClosable(syntax::Expr const& function)
{
    auto const& named = functionIn(function);
    if (auto const* const lambda = std::get_if<syntax::Lambda>(&named.node))
        return canBeNew(*lambda->body);
    if (auto const* const lambda = std::get_if<syntax::PlaceholderLambda>(&named.node))
        return canBeNew(*lambda->body);
    if (auto const* const both = std::get_if<syntax::Binary>(&named.node);
        both != nullptr
        && (both->op == syntax::BinaryOp::ComposeForward || both->op == syntax::BinaryOp::ComposeBackward))
        return makesClosable(*both->left) || makesClosable(*both->right);

    auto const member = _file.members.find(named.id);
    auto const* const target = member == _file.members.end() ? targetOf(named.id) : &member->second.function;
    auto type = typeOf(named);
    if (target != nullptr)
    {
        if (std::holds_alternative<CaseRef>(*target))
            return false;
        if (auto const* const local = std::get_if<LocalRef>(target);
            local != nullptr && _body.generics.contains(local->local))
            return false; // Like the other generic ones; what is given to it is looked at anyway.
        if (std::holds_alternative<BuiltinRef>(*target) || std::holds_alternative<ImportRef>(*target)
            || std::holds_alternative<TopLevelRef>(*target))
            type = declaredTypeOf(*target);
    }
    while (auto const* const next = typeAs<typedtree::FunctionType>(type))
        type = next->result;
    // What stands for a type variable was given to it.
    return !_uses.type(type) || canHoldClosable(type, Variables::ComeFromOutside);
}

bool Lowerer::canBeNew(syntax::Expr const& expr)
{
    auto const* const target = targetOf(expr.id);
    if ((target != nullptr && std::holds_alternative<CaseRef>(*target)) || !canHoldClosable(typeOf(expr)))
        return false;
    auto const isPropertyRead = [&](Target const& name) {
        return isProperty(name, syntax::AccessorKind::Get);
    };
    if (target != nullptr && isPropertyRead(*target))
        return true;
    if (isKept(_file, expr, isPropertyRead))
        return ownerOf(expr) == nullptr;
    auto const canGiveNew = [&](syntax::Expr const* value) {
        return typeAs<typedtree::FunctionType>(typeOf(*value)) == nullptr ? canBeNew(*value)
                                                                          : makesClosable(*value);
    };
    if (auto const* const callee = calleeOf(_file, expr))
        return makesClosable(*callee) || std::ranges::any_of(argumentsOf(_file, expr), canGiveNew);
    if (auto const* const list = std::get_if<syntax::Comprehension>(&expr.node);
        list != nullptr && canBeNew(*list->body))
        return true;
    return std::ranges::any_of(valuesIn(_file, expr, CallResult::MayBeArgument), canGiveNew);
}

bool Lowerer::isClosing(syntax::Expr const& function) const
{
    auto const* const target = targetOf(functionIn(function).id);
    auto const* const builtin = target == nullptr ? nullptr : std::get_if<BuiltinRef>(target);
    return builtin != nullptr && _uses.isClosing(builtin->name);
}

bool Lowerer::isTakenCareOf(syntax::Expr const& body, ClosedNames const& names) const
{
    if (!closedResultsOf(_file, body, names).empty())
        return true;
    auto const isNamed = [&](syntax::Expr const* argument) {
        auto const* const target = targetOf(argument->id);
        auto const* const local = target == nullptr ? nullptr : std::get_if<LocalRef>(target);
        return local != nullptr && names.contains(local->local);
    };
    return anyExpr(body, [&](syntax::Expr const& expr) {
        auto const* const callee = calleeOf(_file, expr);
        return callee != nullptr && isClosing(*callee)
               && std::ranges::any_of(argumentsOf(_file, expr), isNamed);
    });
}

bool Lowerer::isClosable(TypeId type) const
{
    auto const* const named = typeAs<typedtree::NamedType>(type);
    auto const* const declaration =
        named == nullptr ? nullptr : _tree.findTypeDecl(named->module, named->name);
    return declaration != nullptr && declaration->closedBy.has_value();
}

std::string Lowerer::hintFor(syntax::Expr const& value)
{
    return isClosable(typeOf(value)) ? "bind it with 'let use'"
                                     : "take it apart with 'match': an arm closes what it names";
}

void Lowerer::warn(syntax::NodeId node, SourceRange range, std::string message, std::string hint)
{
    if (_warned.insert(node).second)
        _diagnostics.warning(range, std::move(message), std::move(hint));
}

void Lowerer::warnOfArm(syntax::Arm const& arm, Closables const& found, ArmPlace place)
{
    if (place == ArmPlace::Try)
        return;
    for (auto const& [pattern, subject, names]: found.kept)
        if (canBeNew(*subject) && !isTakenCareOf(*arm.body, names))
            warn(pattern->id,
                 pattern->range,
                 std::format("nothing closes '{}' if it is a new value", names.begin()->second),
                 "bind it with 'let use', or open it in a 'match' of its own");
    for (auto const& [pattern, subject, names]: found.unnamed)
    {
        auto const type = typeOf(pattern->id);
        auto const isWhole = isClosable(type);
        // A later arm may get only what has nothing to close, such as an `Error`.
        if ((!isWhole && place == ArmPlace::Later) || !canHoldClosable(type) || !canBeNew(*subject)
            || isTakenCareOf(*arm.body, names))
            continue;
        // If a part of the subject belongs to a name, this can be that part, unless a function made the
        // whole.
        auto const* const callee = calleeOf(_file, *subject);
        auto const isOwned = ownerOf(*subject) != nullptr;
        if (isOwned && (!isWhole || callee == nullptr || !makesClosable(*callee)))
            continue;
        if (auto const* const name = std::get_if<syntax::NamePattern>(&pattern->node))
            warn(pattern->id,
                 pattern->range,
                 std::format("'{}' holds a value that nothing closes", name->name),
                 "take it apart here: an arm closes what it names");
        else if (isOwned)
            warn(pattern->id,
                 pattern->range,
                 "nothing closes this value if it is a new one",
                 "bind it with 'let use'");
        else
            warn(pattern->id,
                 pattern->range,
                 "nothing closes this value",
                 std::string { isWhole ? NameIt : TakeApart });
    }
}

void Lowerer::warnOfUnclosed(syntax::Expr const& expr)
{
    // What still holds the value has an owner, or is looked at itself.
    auto const* const callee = calleeOf(_file, expr);
    auto const* const field = std::get_if<syntax::Field>(&expr.node);
    if ((callee == nullptr && (field == nullptr || targetOf(expr.id) != nullptr))
        || typeAs<typedtree::FunctionType>(typeOf(expr)) != nullptr || canHoldClosable(typeOf(expr)))
        return;
    auto const isLost = [&](syntax::Expr const& value) {
        return canHoldClosable(typeOf(value)) && canBeNew(value) && ownerOf(value) == nullptr;
    };
    if (callee == nullptr)
    {
        if (isLost(*field->base))
            warn(field->base->id, field->base->range, "nothing closes this value", hintFor(*field->base));
        return;
    }
    auto const arguments = argumentsOf(_file, expr);
    auto const isClosed = [&](syntax::Expr const* argument) {
        return isClosing(*argument);
    };
    if (isClosing(*callee) || std::ranges::any_of(arguments, isClosed))
        return;
    auto const takesFunction = std::ranges::any_of(arguments, [&](syntax::Expr const* argument) {
        return typeAs<typedtree::FunctionType>(typeOf(*argument)) != nullptr;
    });
    auto const& function = functionIn(*callee);
    auto const member = _file.members.find(function.id);
    auto const* const target =
        member == _file.members.end() ? targetOf(function.id) : &member->second.function;
    // The built-in functions do not close what they are given.
    auto const isSure = target != nullptr && std::holds_alternative<BuiltinRef>(*target) && !takesFunction;
    for (auto const* const argument: arguments)
        if (isLost(*argument))
            warn(argument->id,
                 argument->range,
                 isSure ? "nothing closes this value" : "nothing closes this value unless the function does",
                 hintFor(*argument));
}

} // namespace endo::frontend
