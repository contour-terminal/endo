// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <format>
#include <ranges>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>

#include <frontend/check/OwnershipAnalysis.hpp>
#include <frontend/check/ValueParts.hpp>

/// Warnings about values that nothing finishes.
namespace endo::frontend
{

namespace
{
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
} // namespace

bool OwnershipAnalysis::isTakenCareOf(syntax::Expr const& body, ClosedNames const& names)
{
    if (std::ranges::any_of(closedResultsOf(_file, body, names, holdTest()),
                            [](ClosedResult const& result) { return result.how != GivenAs::Later; }))
        return true;
    auto const isNamed = [&](syntax::Expr const* argument) {
        auto const* const local = localOf(argument->id);
        return local != nullptr && names.contains(*local);
    };
    return anyExpr(body, [&](syntax::Expr const& expr) {
        auto const* const callee = calleeOf(_file, expr);
        return callee != nullptr && isFinishing(*callee)
               && std::ranges::any_of(givenIn(_file, expr), isNamed);
    });
}

void OwnershipAnalysis::warn(syntax::NodeId node, SourceRange range, std::string message, std::string hint)
{
    if (_warned.insert(node).second)
        _reports.warning(range, std::move(message), std::move(hint));
}

void OwnershipAnalysis::warnOfArm(syntax::Arm const& arm, ArmValues const& found, ArmPlace place)
{
    if (place == ArmPlace::Try)
        return;
    for (auto const& [pattern, subject, names]: found.kept)
        if (canBeNew(*subject) && !isTakenCareOf(*arm.body, names))
            warn(pattern->id,
                 pattern->range,
                 std::format("nothing {}s '{}' if it is a new value",
                             kindIn(pattern->id, subject->id).verb,
                             names.begin()->second),
                 "bind it with 'let use', or open it in a 'match' of its own");
    for (auto const& [pattern, subject, names]: found.unnamed)
    {
        auto const isWhole = kindOf(pattern->id) != nullptr;
        // A later arm may get only what has nothing to finish, such as an `Error`.
        if ((!isWhole && place == ArmPlace::Later) || !canHold(pattern->id) || !canBeNew(*subject)
            || isTakenCareOf(*arm.body, names))
            continue;
        // If a part of the subject belongs to a name, this can be that part, unless a function made the
        // whole.
        auto const* const callee = calleeOf(_file, *subject);
        auto const isOwned = ownerOf(*subject) != nullptr;
        if (isOwned && (!isWhole || callee == nullptr || !makesNew(*callee)))
            continue;
        auto const verb = kindIn(pattern->id, subject->id).verb;
        if (auto const* const name = std::get_if<syntax::NamePattern>(&pattern->node))
            warn(pattern->id,
                 pattern->range,
                 std::format("'{}' holds a value that nothing {}s", name->name, verb),
                 std::format("take it apart here: an arm {}s what it names", verb));
        else if (isOwned)
            warn(pattern->id,
                 pattern->range,
                 std::format("nothing {}s this value if it is a new one", verb),
                 "bind it with 'let use'");
        else
            warn(pattern->id,
                 pattern->range,
                 std::format("nothing {}s this value", verb),
                 std::format(
                     "{}: an arm {}s what it names", isWhole ? "give it a name" : "take it apart", verb));
    }
}

void OwnershipAnalysis::warnOfUnfinished(syntax::Expr const& expr)
{
    // What still holds the value has an owner, or is looked at itself.
    auto const* const callee = calleeOf(_file, expr);
    auto const* const field = std::get_if<syntax::Field>(&expr.node);
    if ((callee == nullptr && (field == nullptr || targetOf(expr.id) != nullptr)) || isFunction(expr.id)
        || canHold(expr.id))
        return;
    auto const isLost = [&](syntax::Expr const& value) {
        return canHold(value.id) && canBeNew(value) && ownerOf(value) == nullptr;
    };
    auto const warnOf = [&](syntax::Expr const& value, std::string_view unless) {
        auto const verb = kindIn(value.id, value.id).verb;
        warn(value.id,
             value.range,
             std::format("nothing {}s this value{}", verb, unless),
             kindOf(value.id) != nullptr
                 ? std::string { "bind it with 'let use'" }
                 : std::format("take it apart with 'match': an arm {}s what it names", verb));
    };
    if (callee == nullptr)
    {
        if (isLost(*field->base))
            warnOf(*field->base, "");
        return;
    }
    auto const arguments = givenIn(_file, expr);
    auto const finishes = [&](syntax::Expr const* argument) {
        return isFinishing(*argument);
    };
    if (isFinishing(*callee) || std::ranges::any_of(arguments, finishes))
        return;
    auto const takesFunction = std::ranges::any_of(
        arguments, [&](syntax::Expr const* argument) { return isFunction(argument->id); });
    auto const& function = functionIn(*callee);
    auto const member = _file.members.find(function.id);
    auto const* const target =
        member == _file.members.end() ? targetOf(function.id) : &member->second.function;
    // The built-in functions do not finish what they are given.
    auto const isSure = target != nullptr && std::holds_alternative<BuiltinRef>(*target) && !takesFunction;
    for (auto const* const argument: arguments)
        if (isLost(*argument))
            warnOf(*argument, isSure ? "" : " unless the function does");
}

} // namespace endo::frontend
