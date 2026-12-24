// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <format>
#include <ranges>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/check/OwnershipAnalysis.hpp>
#include <frontend/check/ValueParts.hpp>
#include <frontend/syntax/LostNames.hpp>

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

bool OwnershipAnalysis::isTakenCareOf(syntax::Expr const& body, ClosedNames const& fromPattern)
{
    auto const names = withOtherNames(_file, body, fromPattern, _tests);
    auto const isGivenOn =
        std::ranges::any_of(closedResultsOf(_file, body, names, _tests),
                            [](ClosedResult const& result) { return result.how != GivenAs::Later; });
    // If a name holds several values, it is known which part of it that is.
    auto const locals = fromPattern | std::views::keys | std::ranges::to<std::vector>();
    auto const hasParts = std::ranges::any_of(fromPattern | std::views::values,
                                              [](ClosedName const& name) { return name.part.has_value(); });
    if (isGivenOn && (hasParts || _sources.keptIn(body, locals) != Kept::Unsure))
        return true;
    auto const isNamed = [&](syntax::Expr const* argument) {
        auto const* const local = _values.localOf(argument->id);
        return local != nullptr && names.contains(*local);
    };
    auto const finishes = [&](syntax::Expr const* function) {
        return _values.isFinishing(*function);
    };
    return anyExpr(body, [&](syntax::Expr const& expr) {
        auto const* const callee = calleeOf(_file, expr);
        if (callee == nullptr)
            return false;
        // Also `each File.close files`.
        auto const arguments = givenIn(_file, expr);
        return (finishes(callee) || std::ranges::any_of(arguments, finishes))
               && std::ranges::any_of(arguments, isNamed);
    });
}

void OwnershipAnalysis::warn(syntax::NodeId node, SourceRange range, std::string message, std::string hint)
{
    if (_warned.insert(node).second)
        _reports.warning(range, std::move(message), std::move(hint));
}

void OwnershipAnalysis::warnOfArm(syntax::Arm const& arm, ArmValues const& found, ArmPlace place)
{
    for (auto const& [pattern, subject, names]: found.unsure)
        if (!isTakenCareOf(*arm.body, names))
        {
            auto const& name = std::holds_alternative<syntax::AsPattern>(pattern->node)
                                   ? *std::get<syntax::AsPattern>(pattern->node).name
                                   : *pattern;
            warnOfUnknown(pattern->id,
                          pattern->range,
                          std::get<syntax::NamePattern>(name.node).name,
                          _values.kindIn(pattern->id, subject->id),
                          false);
        }
    if (place == ArmPlace::Try)
        return;
    for (auto const& [pattern, subject, names]: found.unnamed)
    {
        auto const isWhole = _values.kindOf(pattern->id) != nullptr;
        // A later arm may get only what has nothing to finish, such as an `Error`.
        if ((!isWhole && place == ArmPlace::Later) || !_values.canHold(pattern->id))
            continue;
        auto const origin = _sources.originOf(*subject);
        auto const isUnsure = origin.kind == Origin::Kind::NotSure;
        if ((!isUnsure && !(origin.kind == Origin::Kind::New && origin.hasNew))
            || isTakenCareOf(*arm.body, names))
            continue;
        auto const& kind = _values.kindIn(pattern->id, subject->id);
        auto const* const name = std::get_if<syntax::NamePattern>(&pattern->node);
        if (isUnsure)
            warnOfUnknown(pattern->id,
                          pattern->range,
                          name == nullptr ? std::string_view {} : std::string_view { name->name },
                          kind,
                          false);
        else if (name != nullptr)
            warn(pattern->id,
                 pattern->range,
                 std::format("'{}' holds a value that nothing {}s", name->name, kind.verb),
                 std::format("take it apart here: an arm {}s what it names", kind.verb));
        else
            warn(pattern->id,
                 pattern->range,
                 std::format("nothing {}s this value", kind.verb),
                 std::format("{}: an arm {}s what it names",
                             isWhole ? "give it a name" : "take it apart",
                             kind.verb));
    }
}

void OwnershipAnalysis::warnOfUnknown(
    syntax::NodeId node, SourceRange range, std::string_view name, OwnedKind const& kind, bool isNew)
{
    warn(node,
         range,
         std::format("nobody is known to {} {}",
                     kind.verb,
                     name.empty() ? std::string { "this value" } : std::format("'{}'", name)),
         isNew ? std::format("{} it when nobody uses it any more", kind.verb)
               : std::format("if it is yours, {} it", kind.verb));
}

void OwnershipAnalysis::warnOfLoop(syntax::For const& loop, Origin const& origin)
{
    auto const isNew = origin.kind == Origin::Kind::New;
    if (origin.kind == Origin::Kind::Belongs || (isNew && !origin.hasNew)
        || _result.loops.contains(loop.pattern->id))
        return;
    syntax::forEachName(*loop.pattern, [&](syntax::Pattern const& name) {
        auto const* const local = _values.localOf(name.id);
        if (local == nullptr || !_values.holdsKind(name.id)
            || isTakenCareOf(*loop.body, ClosedNames { { *local, ClosedName {} } }))
            return;
        auto const& kind = _values.kindIn(name.id, loop.source->id);
        auto const& text = std::get<syntax::NamePattern>(name.node).name;
        if (!isNew || _values.kindOf(name.id) != nullptr)
            warnOfUnknown(name.id, name.range, text, kind, isNew);
        else
            warn(name.id,
                 name.range,
                 std::format("'{}' holds a value that nothing {}s", text, kind.verb),
                 std::format("make it in the loop, and take it apart with 'match': an arm {}s what it names",
                             kind.verb));
    });
}

void OwnershipAnalysis::warnOfElements(syntax::Comprehension const& list)
{
    for (auto const& generator: list.generators)
    {
        if (!_values.canHold(generator.pattern->id))
            continue;
        auto const origin = _sources.originOf(*generator.source);
        if (origin.kind != Origin::Kind::New || !origin.hasNew)
            continue;
        auto locals = std::vector<typedtree::LocalId> {};
        syntax::forEachName(*generator.pattern, [&](syntax::Pattern const& name) {
            if (auto const* const local = _values.localOf(name.id))
                locals.push_back(*local);
        });
        if (!generator.guard && _sources.keptIn(*list.body, locals) != Kept::Never)
            continue;
        auto const verb = _values.kindIn(generator.pattern->id, generator.source->id).verb;
        warn(generator.pattern->id,
             generator.pattern->range,
             std::format("nothing {}s each of these values", verb),
             std::format("write a 'for' loop, which {}s what it takes", verb));
    }
}

void OwnershipAnalysis::warnOfUnfinished(syntax::Expr const& expr)
{
    // What still holds the value has an owner, or is looked at itself.
    auto const* const callee = calleeOf(_file, expr);
    auto const* const field = std::get_if<syntax::Field>(&expr.node);
    if ((callee == nullptr && (field == nullptr || _values.targetOf(expr.id) != nullptr))
        || _values.isFunction(expr.id) || _values.canHold(expr.id))
        return;
    auto const warnOf = [&](syntax::Expr const& value, std::string_view unless) {
        if (!_values.canHold(value.id))
            return;
        auto const origin = _sources.originOf(value);
        auto const& kind = _values.kindIn(value.id, value.id);
        auto const verb = kind.verb;
        if (origin.kind == Origin::Kind::NotSure)
            warnOfUnknown(value.id, value.range, {}, kind, false);
        if (origin.kind != Origin::Kind::New || !origin.hasNew)
            return;
        warn(value.id,
             value.range,
             std::format("nothing {}s this value{}", verb, unless),
             _values.kindOf(value.id) != nullptr
                 ? std::string { "bind it with 'let use'" }
                 : std::format("take it apart with 'match': an arm {}s what it names", verb));
    };
    if (callee == nullptr)
    {
        warnOf(*field->base, "");
        return;
    }
    auto const arguments = givenIn(_file, expr);
    auto const finishes = [&](syntax::Expr const* argument) {
        return _values.isFinishing(*argument);
    };
    if (_values.isFinishing(*callee) || std::ranges::any_of(arguments, finishes))
        return;
    auto const takesFunction = std::ranges::any_of(
        arguments, [&](syntax::Expr const* argument) { return _values.isFunction(argument->id); });
    auto const* const target = _values.functionOf(*callee);
    // The built-in functions do not finish what they are given.
    auto const isSure = target != nullptr && std::holds_alternative<BuiltinRef>(*target) && !takesFunction;
    for (auto const* const argument: arguments)
        warnOf(*argument, isSure ? "" : " unless the function does");
}

} // namespace endo::frontend
