// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>

#include <frontend/check/NumberText.hpp>
#include <frontend/check/TypeErrors.hpp>

namespace endo::frontend
{

namespace
{
    using typedtree::Primitive;

    [[nodiscard]] bool isFloat(Unifier const& unifier, TermId id)
    {
        return unifier.is(id, Primitive::F64) || unifier.is(id, Primitive::F32);
    }

    /// @return Whether a type is a number type that is known, and not only that it is one.
    [[nodiscard]] bool isKnownNumber(Unifier const& unifier, TermId id)
    {
        return unifier.kind(id) == TermKind::Primitive && unifier.isNumber(id);
    }

    /// @return The type that a number has or gets; none if it is an integer whose type is still open.
    [[nodiscard]] std::optional<Primitive> numberType(Unifier const& unifier, TermId id)
    {
        if (unifier.kind(id) == TermKind::Primitive)
            return unifier.primitiveOf(id);
        auto const isFraction =
            unifier.kind(id) == TermKind::Variable && unifier.state(id).numbers == Fractions;
        return isFraction ? std::optional { Primitive::F64 } : std::nullopt;
    }

    /// @return The name of the one of two number types that has more values.
    [[nodiscard]] std::string_view widerOf(Unifier const& unifier, TermId left, TermId right)
    {
        using typedtree::NumberClass;
        auto const rank = [](std::optional<Primitive> type) {
            if (!type)
                return std::pair { 0U, 0U };
            auto const& info = primitiveInfo(*type);
            // The classes are in this order: integers of a fixed size, unlimited ones, and fractions.
            auto const isFixed = (std::to_underlying(info.numberClass) & FixedIntegers) != 0;
            auto const wideness =
                isFixed ? std::to_underlying(NumberClass::Unsigned) : std::to_underlying(info.numberClass);
            return std::pair { unsigned { wideness }, unsigned { info.bits } };
        };
        auto const one = numberType(unifier, left);
        auto const other = numberType(unifier, right);
        return primitiveInfo((rank(one) < rank(other) ? other : one).value_or(Primitive::F64)).name;
    }
} // namespace

std::string shortCode(syntax::Expr const& expr)
{
    if (auto const* const name = std::get_if<syntax::Name>(&expr.node))
        return name->name;
    if (std::holds_alternative<syntax::UnitLit>(expr.node))
        return "()";
    auto const* const number = std::get_if<syntax::NumberLit>(&expr.node);
    auto const isPlain = number != nullptr && !number->unit && !number->text.starts_with('-');
    return isPlain ? number->text : "…";
}

syntax::Expr const& valueOf(syntax::Expr const& expr)
{
    auto const* value = &expr;
    while (true)
    {
        auto const* next = static_cast<syntax::Expr const*>(nullptr);
        if (auto const* const paren = std::get_if<syntax::Paren>(&value->node))
            next = paren->inner.get();
        else if (auto const* const let = std::get_if<syntax::LetIn>(&value->node))
            next = let->body.get();
        else if (auto const* const block = std::get_if<syntax::Block>(&value->node);
                 block != nullptr && !block->statements.empty())
            if (auto const* const last = std::get_if<syntax::ExprStmt>(&block->statements.back()->node))
                next = last->expr.get();
        if (next == nullptr)
            return *value;
        value = next;
    }
}

std::string asFraction(syntax::Expr const& expr)
{
    auto const* const number = std::get_if<syntax::NumberLit>(&valueOf(expr).node);
    auto const isPlain = number != nullptr && !number->unit
                         && number->text.find_first_not_of("-0123456789") == std::string::npos;
    return isPlain ? number->text + ".0" : std::string {};
}

void TypeErrors::report(SourceRange range, std::string message, std::string hint)
{
    auto const start = [](SourceRange const& each) {
        return std::pair { each.line, each.column };
    };
    auto const next = std::ranges::upper_bound(_misread, start(range), {}, start);
    if (next != _misread.begin())
        if (auto const& last = *std::ranges::prev(next);
            start(range) < std::pair { last.endLine, last.endColumn })
            return;
    _entries.push_back({ .range = range, .message = std::move(message), .hint = std::move(hint) });
}

void TypeErrors::mismatch(syntax::Expr const& expr, TermId expected, TermId actual, UnifyError const& error)
{
    auto const& value = valueOf(expr);
    mismatch(value.range, &value, expected, actual, error);
}

void TypeErrors::mismatch(SourceRange range, TermId expected, TermId actual, UnifyError const& error)
{
    mismatch(range, nullptr, expected, actual, error);
}

void TypeErrors::mismatch(
    SourceRange range, syntax::Expr const* expr, TermId expected, TermId actual, UnifyError const& error)
{
    auto write = TermWriter { _unifier };
    // A literal where a value of any type is needed, as in `let f (x: 'a): 'a = 1`, is simply the wrong one.
    auto const isAnyNeeded = _unifier.kind(expected) == TermKind::Rigid;
    switch (isAnyNeeded && error.kind == UnifyError::Kind::NoNumber ? UnifyError::Kind::Mismatch : error.kind)
    {
        case UnifyError::Kind::Mismatch:
            report(range,
                   write.format("expected {}, got {}", expected, actual),
                   hintFor(expr, expected, actual));
            return;
        case UnifyError::Kind::Infinite:
            report(range,
                   write.format("the type of this would contain itself: {} is needed, and it is {}",
                                expected,
                                actual));
            return;
        case UnifyError::Kind::NoNumber:
            report(range,
                   std::format("a number is needed here, but {} can be any type", write(error.culprit)),
                   "write a number type in its place, as in (x: i64)");
            return;
        case UnifyError::Kind::Limit: break;
    }
    auto const culprit = write(error.culprit);
    switch (error.limit)
    {
        case TypeLimit::FunctionFree:
            report(range,
                   std::format(
                       "a 'ref' or a 'let mut' at the top level cannot hold a function, and this has the "
                       "type {}",
                       culprit));
            return;
        case TypeLimit::Ordered:
            report(range,
                   std::format("values of the type {} cannot be compared with '<' and the like", culprit));
            return;
        default: report(range, std::format("values of the type {} cannot be compared", culprit)); return;
    }
}

void TypeErrors::addToHint(std::string_view more)
{
    if (_entries.empty())
        return;
    auto& hint = _entries.back().hint;
    hint += std::format("{}{}", hint.empty() ? "" : "; ", more);
}

std::string TypeErrors::hintFor(syntax::Expr const* expr, TermId expected, TermId actual) const
{
    if (isFloat(_unifier, expected) && expr != nullptr)
        if (auto const fraction = asFraction(*expr); !fraction.empty())
            return std::format("write {}", fraction);
    if (isKnownNumber(_unifier, expected) && _unifier.isNumber(actual))
        return std::format("convert it with '{}'", primitiveInfo(_unifier.primitiveOf(expected)).name);
    if (_unifier.is(expected, Primitive::Str) && _unifier.isNumber(actual))
        return "convert it with 'toText'";
    if (_unifier.kind(expected) == TermKind::Result && _unifier.is(actual, Primitive::Unit))
        return "write Ok () behind it, on a line of its own";
    // Such as `ls "." |> …`.
    if (_unifier.kind(expected) == TermKind::List && _unifier.kind(actual) == TermKind::Result
        && _unifier.kind(_unifier.part(actual, 0)) == TermKind::List)
        return "take the value out of the result: write (…)? around it";
    // `for x in (& ls) do`
    if (_unifier.kind(expected) == TermKind::List && _unifier.kind(actual) == TermKind::Result
        && _unifier.is(_unifier.part(actual, 0), Primitive::Str))
        return "for the lines that a command prints, write (& cmd | (lines))?";
    auto const isFunction = _unifier.kind(actual) == TermKind::Function;
    if (isFunction && _unifier.kind(expected) != TermKind::Function
        && _unifier.kind(expected) != TermKind::Variable)
    {
        auto const* const name = expr == nullptr ? nullptr : std::get_if<syntax::Name>(&expr->node);
        if (name != nullptr && _unifier.is(_unifier.part(actual, 0), Primitive::Unit))
            return std::format("write '{} ()' to call it", name->name);
        return "write the arguments that are missing behind the function";
    }
    return {};
}

void TypeErrors::differentSides(syntax::Expr const& expr, TermId left, TermId right)
{
    auto write = TermWriter { _unifier };
    auto message = write.format("the two sides have different types: {} and {}", left, right);
    auto hint = std::string {};
    auto const* const binary = std::get_if<syntax::Binary>(&expr.node);
    if (binary != nullptr && _unifier.isNumber(left) && _unifier.isNumber(right))
    {
        auto const& whole = isFloat(_unifier, left) ? binary->right : binary->left;
        auto const fraction = asFraction(*whole);
        hint = fraction.empty()
                   ? std::format("convert one side, as in '{} n'", widerOf(_unifier, left, right))
                   : std::format("convert one side: write {}", fraction);
    }
    report(expr.range, std::move(message), std::move(hint));
}

void TypeErrors::tooLarge(SourceRange range)
{
    report(range, "the type of this is too large", "write a type with a name of its own for its parts");
}

void TypeErrors::moveTo(Diagnostics& diagnostics) &&
{
    std::ranges::stable_sort(
        _entries, {}, [](Entry const& entry) { return std::tuple { entry.range.line, entry.range.column }; });
    for (auto& entry: _entries)
        diagnostics.error(entry.range, std::move(entry.message), std::move(entry.hint));
}

} // namespace endo::frontend
