// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <span>
#include <string>
#include <string_view>

#include <frontend/check/Inferrer.hpp>
#include <frontend/syntax/Table.hpp>

/// Arithmetic with sizes and times.
namespace endo::frontend
{

namespace
{
    using typedtree::Primitive;

    /// A built-in type that arithmetic works on.
    struct QuantityType
    {
        std::string_view name;  ///< Its name.
        std::string_view field; ///< The field with its number.
    };

    constexpr auto QuantityTypes = std::to_array<QuantityType>({
        { .name = "Size", .field = "bytes" },
        { .name = "TimeSpan", .field = "milliseconds" },
    });

    /// What stands on the other side of an operator.
    enum class OtherSide : uint8_t
    {
        Same,        ///< The same type, on both sides.
        Count,       ///< An `i64`, on either side.
        CountBehind, ///< An `i64` on the right.
    };

    /// An operator for sizes and times. Its result has their type.
    struct QuantityOperator
    {
        syntax::BinaryOp op; ///< The operator.
        OtherSide other;     ///< What it takes.
    };

    constexpr auto QuantityOperators = std::to_array<QuantityOperator>({
        { .op = syntax::BinaryOp::Add, .other = OtherSide::Same },
        { .op = syntax::BinaryOp::Subtract, .other = OtherSide::Same },
        { .op = syntax::BinaryOp::Multiply, .other = OtherSide::Count },
        { .op = syntax::BinaryOp::Divide, .other = OtherSide::CountBehind },
    });
} // namespace

bool Inferrer::quantityArithmetic(syntax::Expr const& expr,
                                  syntax::Binary const& node,
                                  std::string_view sign,
                                  TermId left,
                                  TermId right,
                                  TermId expected)
{
    auto const quantityOf = [&](TermId type) -> QuantityType const* {
        if (_unifier.kind(type) != TermKind::Named || _unifier.nameOf(type).module != BuiltinModule)
            return nullptr;
        return syntax::findRow(
            QuantityTypes, std::string_view { _unifier.nameOf(type).name }, &QuantityType::name);
    };
    auto const isLeft = quantityOf(left) != nullptr;
    auto const quantity = isLeft ? left : right;
    auto const* const info = quantityOf(quantity);
    if (info == nullptr)
        return false;
    auto const other = isLeft ? right : left;
    if (_unifier.kind(other) == TermKind::Any)
    {
        giveUp(expr, expected);
        return true;
    }

    auto const* const rule = syntax::findRow(QuantityOperators, node.op, &QuantityOperator::op);
    if (rule == nullptr)
    {
        _errors.report(expr.range,
                       std::format("'{}' cannot be used with {}", sign, info->name),
                       std::format("calculate with its '{}'", info->field));
        giveUp(expr, expected);
        return true;
    }
    auto const isPlaceRight = isLeft || rule->other != OtherSide::CountBehind;
    auto const needed = rule->other == OtherSide::Same ? quantity : primitive(Primitive::I64);
    if (isPlaceRight && _unifier.unify(needed, other))
    {
        give(expr, expected, quantity);
        return true;
    }

    auto write = TermWriter { _unifier };
    auto const got = std::format("got {} and {}", write(left), write(right));
    auto const isRatio = rule->other == OtherSide::CountBehind && quantityOf(left) == quantityOf(right);
    _errors.report(expr.range,
                   rule->other == OtherSide::Same
                       ? std::format("'{}' needs {} on both sides, {}", sign, info->name, got)
                       : std::format("'{}' needs {} and i64, {}", sign, info->name, got),
                   isRatio ? std::format("divide what is in their '{}'", info->field) : std::string {});
    giveUp(expr, expected);
    return true;
}

} // namespace endo::frontend
