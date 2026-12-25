// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <utility>

#include "Validator.hpp"

namespace endo::typedtree
{

namespace
{
    /// A kind of node, or an operator, that can need a mark whatever it is used for.
    enum class MarkPlace : uint8_t
    {
        Add,
        Sub,
        Mul,
        Div,
        Mod,
        Pow,
        Negate,
        Index,
        NarrowingConvert,
        Unreachable,
    };

    /// Says that a place needs a mark for certain types of its value.
    struct MarkRule
    {
        MarkKind mark {};
        MarkPlace place;
        uint8_t types {}; ///< NumberClass bits.
    };

    constexpr uint8_t anyOf(std::initializer_list<NumberClass> classes)
    {
        auto bits = 0U;
        for (auto const numberClass: classes)
            bits |= std::to_underlying(numberClass);
        return static_cast<uint8_t>(bits);
    }

    constexpr auto Signed = anyOf({ NumberClass::Signed });
    constexpr auto FixedSize = anyOf({ NumberClass::Signed, NumberClass::Unsigned });
    constexpr auto Whole = anyOf({ NumberClass::Signed, NumberClass::Unsigned, NumberClass::BigInt });
    constexpr auto Anything = anyOf({
        NumberClass::None,
        NumberClass::Signed,
        NumberClass::Unsigned,
        NumberClass::BigInt,
        NumberClass::Float,
    });

    /// The marks of all nodes but calls, in the order of MarkKind, which is the order on a node.
    constexpr auto MarkRules = std::to_array<MarkRule>({
        { .mark = MarkKind::Overflow, .place = MarkPlace::Add, .types = FixedSize },
        { .mark = MarkKind::Overflow, .place = MarkPlace::Sub, .types = FixedSize },
        { .mark = MarkKind::Overflow, .place = MarkPlace::Mul, .types = FixedSize },
        { .mark = MarkKind::Overflow, .place = MarkPlace::Pow, .types = FixedSize },
        { .mark = MarkKind::Overflow, .place = MarkPlace::Div, .types = Signed },
        { .mark = MarkKind::Overflow, .place = MarkPlace::Negate, .types = FixedSize },
        { .mark = MarkKind::DivisionByZero, .place = MarkPlace::Div, .types = Whole },
        { .mark = MarkKind::DivisionByZero, .place = MarkPlace::Mod, .types = Whole },
        { .mark = MarkKind::Index, .place = MarkPlace::Index, .types = Anything },
        { .mark = MarkKind::Narrowing, .place = MarkPlace::NarrowingConvert, .types = Whole },
        { .mark = MarkKind::NegativeExponent, .place = MarkPlace::Pow, .types = Whole },
        { .mark = MarkKind::Unreachable, .place = MarkPlace::Unreachable, .types = Anything },
    });

    /// By ArithOp.
    constexpr auto ArithPlaces = std::to_array<MarkPlace>({
        MarkPlace::Add,
        MarkPlace::Sub,
        MarkPlace::Mul,
        MarkPlace::Div,
        MarkPlace::Mod,
        MarkPlace::Pow,
    });
    static_assert(ArithPlaces.size() == std::to_underlying(ArithOp::Pow) + 1);

    constexpr auto NoNumber = PrimitiveInfo {
        .primitive = Primitive::Unit,
        .name = "",
        .numberClass = NumberClass::None,
        .bits = 0,
    };

    PrimitiveInfo const& numberInfo(Tree const& tree, TypeId type)
    {
        auto const* const primitive = std::get_if<PrimitiveType>(&tree.types()[type]);
        return primitive ? primitiveInfo(primitive->primitive) : NoNumber;
    }

    /// @return Whether the whole number type `to` cannot hold every value of `from`.
    bool narrows(PrimitiveInfo const& from, PrimitiveInfo const& to)
    {
        if (from.numberClass == NumberClass::Float)
            return true;
        if (to.numberClass == NumberClass::BigInt)
            return false;
        if (from.numberClass == NumberClass::BigInt)
            return true;
        if (from.numberClass == to.numberClass)
            return from.bits > to.bits;
        // An unsigned type fits into a larger signed one, a signed type into no unsigned one.
        return from.numberClass == NumberClass::Signed || from.bits >= to.bits;
    }

    /// @return The value of a float literal, also behind a minus; nothing for any other expression.
    std::optional<double> literalOf(Tree const& tree, ExprId id)
    {
        auto const& expr = tree.expr(id);
        if (std::holds_alternative<NegateExpr>(expr.kind) && !expr.children.empty())
            return literalOf(tree, expr.children.front());
        auto const* const literal = std::get_if<FloatExpr>(&expr.kind);
        return literal == nullptr ? std::nullopt : std::optional { literal->value };
    }

    /// No operand is not-a-number, since each operation that could make one has the mark. But it can be
    /// infinite.
    /// @param expr A float, computed from two others.
    /// @return Whether some operands could give not-a-number. A literal often shows that none can.
    bool canBeNotANumber(Tree const& tree, Expr const& expr, ArithOp op)
    {
        auto const anyLiteral = [&](auto const& isFine) {
            return std::ranges::any_of(expr.children, [&](ExprId id) {
                auto const value = literalOf(tree, id);
                return value && std::isfinite(*value) && isFine(*value);
            });
        };
        switch (op)
        {
            // Only two infinities can cancel out.
            case ArithOp::Add:
            case ArithOp::Sub: return !anyLiteral([](double) { return true; });
            // Only 0 times infinity, 0 / 0, and infinity / infinity.
            case ArithOp::Mul:
            case ArithOp::Div: return !anyLiteral([](double value) { return value != 0.0; });
            case ArithOp::Mod: return true;
            case ArithOp::Pow: break;
        }
        // Only a negative number with a fraction in its exponent.
        auto const exponent = expr.children.size() < 2 ? std::nullopt : literalOf(tree, expr.children[1]);
        return !exponent || !std::isfinite(*exponent) || std::trunc(*exponent) != *exponent;
    }

    std::optional<MarkPlace> placeOf(Tree const& tree, Expr const& expr)
    {
        if (auto const* arith = std::get_if<ArithExpr>(&expr.kind))
            return ArithPlaces[std::to_underlying(arith->op)];
        if (std::holds_alternative<NegateExpr>(expr.kind))
            return MarkPlace::Negate;
        if (std::holds_alternative<IndexExpr>(expr.kind))
            return MarkPlace::Index;
        if (std::holds_alternative<UnreachableExpr>(expr.kind))
            return MarkPlace::Unreachable;
        if (std::holds_alternative<ConvertExpr>(expr.kind) && !expr.children.empty())
        {
            auto const& from = numberInfo(tree, tree.expr(expr.children.front()).type);
            if (from.numberClass != NumberClass::None && narrows(from, numberInfo(tree, expr.type)))
                return MarkPlace::NarrowingConvert;
        }
        return std::nullopt;
    }
} // namespace

std::vector<MarkKind> requiredMarks(Tree const& tree, Expr const& expr)
{
    if (auto const* call = std::get_if<CallDirectExpr>(&expr.kind))
    {
        auto const* const used = tree.findUsedFunction(call->target);
        return used ? used->marks : std::vector<MarkKind> {};
    }

    // Only the mark itself says that it belongs to a clause.
    if (std::holds_alternative<UnreachableExpr>(expr.kind) && expr.marks.size() == 1
        && tree.contains(expr.marks.front()) && isOfClause(tree.mark(expr.marks.front()).kind))
        return { tree.mark(expr.marks.front()).kind };

    auto marks = std::vector<MarkKind> {};
    auto const place = placeOf(tree, expr);
    auto const type = std::to_underlying(numberInfo(tree, expr.type).numberClass);
    for (auto const& rule: MarkRules)
        if (rule.place == place && (rule.types & type) != 0)
            marks.push_back(rule.mark);
    if (auto const* const arith = std::get_if<ArithExpr>(&expr.kind);
        arith != nullptr && type == std::to_underlying(NumberClass::Float)
        && canBeNotANumber(tree, expr, arith->op))
        marks.push_back(MarkKind::NotANumber);
    return marks;
}

} // namespace endo::typedtree
