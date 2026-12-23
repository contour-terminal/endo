// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <charconv>
#include <format>
#include <ranges>

#include <frontend/check/Lowerer.hpp>
#include <frontend/check/NumberText.hpp>
#include <frontend/syntax/Table.hpp>

/// Expressions other than operators and calls.
namespace endo::frontend
{

using typedtree::Primitive;

namespace
{
    /// The built-in function that makes a value from a number with a unit.
    struct QuantityMaker
    {
        syntax::Quantity quantity; ///< What the unit measures.
        std::string_view function; ///< It takes the bytes or milliseconds.
    };

    constexpr auto QuantityMakers = std::to_array<QuantityMaker>({
        { .quantity = syntax::Quantity::Size, .function = "Size.fromBytes" },
        { .quantity = syntax::Quantity::Time, .function = "TimeSpan.fromMilliseconds" },
    });

    /// A name for a part of a tuple.
    struct TuplePart
    {
        std::string_view name;
        std::size_t index;
    };

    constexpr auto TupleParts = std::to_array<TuplePart>({
        { .name = "fst", .index = 0 },
        { .name = "snd", .index = 1 },
        { .name = "trd", .index = 2 },
    });

    /// @return The number of a part of a tuple, as in `.0` or `.fst`.
    [[nodiscard]] std::size_t tupleIndex(std::string_view name)
    {
        if (auto const* const known = syntax::findRow(TupleParts, name, &TuplePart::name))
            return known->index;
        auto index = std::size_t { 0 };
        std::from_chars(name.data(), name.data() + name.size(), index);
        return index;
    }

    /// The names of the language that tell which case an option or result is.
    constexpr auto CaseTestNames = std::to_array<std::string_view>({ "isSome", "isNone", "isOk", "isError" });

    /// @return A range from the start of one to the end of another.
    [[nodiscard]] SourceRange join(SourceRange first, SourceRange last)
    {
        return {
            .line = first.line, .column = first.column, .endLine = last.endLine, .endColumn = last.endColumn
        };
    }
} // namespace

ExprId Lowerer::lower(syntax::Expr const& expr, Position position)
{
    return std::visit([&](auto const& node) { return visit(expr, node, position); }, expr.node);
}

std::vector<ExprId> Lowerer::lowerAll(std::span<syntax::ExprPtr const> exprs)
{
    auto result = std::vector<ExprId> {};
    result.reserve(exprs.size());
    for (auto const& expr: exprs)
        result.push_back(lower(*expr));
    return result;
}

// {{{ Literals and names

ExprId Lowerer::visit(syntax::Expr const& expr, syntax::NumberLit const& node, Position position)
{
    auto const type = typeOf(expr);
    if (node.unit)
    {
        auto const amount = add(typedtree::IntExpr { std::format("{}", amountOf(node.text, *node.unit)) },
                                primitive(Primitive::I64),
                                expr.range);
        auto const quantity = syntax::UnitInfos.at(std::to_underlying(*node.unit)).quantity;
        auto const* const maker = syntax::findRow(QuantityMakers, quantity, &QuantityMaker::quantity);
        return callBuiltin(maker->function, {}, { amount }, type, expr.range, position);
    }
    auto const* const known = typeAs<typedtree::PrimitiveType>(type);
    auto const number = known == nullptr ? Primitive::I64 : known->primitive;
    if (primitiveInfo(number).numberClass == typedtree::NumberClass::Float)
        return add(typedtree::FloatExpr { floatOf(node.text, number) }, type, expr.range);
    return add(typedtree::IntExpr { decimalOf(node.text) }, type, expr.range);
}

ExprId Lowerer::visit(syntax::Expr const& expr, syntax::StringLit const& node, Position /*position*/)
{
    return add(typedtree::StringExpr { node.value }, primitive(Primitive::Str), expr.range);
}

ExprId Lowerer::visit(syntax::Expr const& expr, syntax::BoolLit const& node, Position /*position*/)
{
    return add(typedtree::BoolExpr { node.value }, primitive(Primitive::Bool), expr.range);
}

ExprId Lowerer::visit(syntax::Expr const& expr, syntax::UnitLit const& /*node*/, Position /*position*/)
{
    return unitAt(expr.range);
}

ExprId Lowerer::visit(syntax::Expr const& expr, syntax::Name const& /*node*/, Position position)
{
    return finish(functionOf(expr), typeOf(expr), expr.range, position);
}

ExprId Lowerer::visit(syntax::Expr const& expr, syntax::ValueParameter const& /*node*/, Position /*position*/)
{
    return unitAt(expr.range); // Only conditions have it, and these are not lowered.
}

ExprId Lowerer::visit(syntax::Expr const& expr, syntax::ErrorExpr const& /*node*/, Position /*position*/)
{
    return unitAt(expr.range);
}

ExprId Lowerer::visit(syntax::Expr const& expr, syntax::Unreachable const& /*node*/, Position /*position*/)
{
    return add(typedtree::UnreachableExpr {}, typeOf(expr), expr.range);
}

// }}}
// {{{ Functions

ExprId Lowerer::visit(syntax::Expr const& expr, syntax::Lambda const& node, Position /*position*/)
{
    return lambda(node.parameters, *node.body, typeOf(expr), expr.range, nullptr, node.type);
}

ExprId Lowerer::visit(syntax::Expr const& expr, syntax::PlaceholderLambda const& node, Position /*position*/)
{
    auto const type = typeOf(expr);
    return lambda(type, expr.range, [&] {
        auto const* const function = typeAs<typedtree::FunctionType>(type);
        auto const parameter = function == nullptr ? _unit : function->parameter;
        auto const local = newLocal(parameter);
        _placeholders.push_back(local);
        auto const body = lower(*node.body, Position::Tail);
        _placeholders.pop_back();
        return std::pair { std::vector { typedtree::Param { .local = local, .name = {}, .type = parameter } },
                           body };
    });
}

ExprId Lowerer::visit(syntax::Expr const& expr, syntax::Placeholder const& /*node*/, Position /*position*/)
{
    return _placeholders.empty() ? unitAt(expr.range) : localAt(_placeholders.back(), expr.range);
}

// }}}
// {{{ Data

ExprId Lowerer::visit(syntax::Expr const& /*expr*/, syntax::Paren const& node, Position position)
{
    return lower(*node.inner, position);
}

ExprId Lowerer::visit(syntax::Expr const& expr, syntax::Tuple const& node, Position /*position*/)
{
    return add(typedtree::TupleExpr {}, typeOf(expr), expr.range, lowerAll(node.elements));
}

ExprId Lowerer::visit(syntax::Expr const& expr, syntax::List const& node, Position position)
{
    if (node.elements.size() == 1)
        if (auto const* const range = std::get_if<syntax::Range>(&node.elements.front()->node))
            return rangeCall(*range, typeOf(expr), expr.range, position);
    return add(typedtree::ListExpr {}, typeOf(expr), expr.range, lowerAll(node.elements));
}

ExprId Lowerer::visit(syntax::Expr const& expr, syntax::Range const& node, Position position)
{
    return rangeCall(node, typeOf(expr), expr.range, position);
}

ExprId Lowerer::rangeCall(syntax::Range const& node, TypeId type, SourceRange range, Position position)
{
    auto const element = typeOf(*node.first);
    auto bounds = std::vector { lower(*node.first) };
    if (node.step)
        bounds.push_back(lower(*node.step));
    bounds.push_back(lower(*node.last));
    if (isText(element))
        return callBuiltin("charRange", {}, std::move(bounds), type, range, position);
    return callBuiltin(
        node.step ? "rangeStep" : "range", { element }, std::move(bounds), type, range, position);
}

ExprId Lowerer::visit(syntax::Expr const& expr, syntax::Interpolation const& node, Position position)
{
    auto const text = primitive(Primitive::Str);
    auto parts = std::vector<ExprId> {};
    for (auto const& part: node.parts)
    {
        if (auto const* const literal = std::get_if<syntax::StringLit>(&part->node))
        {
            if (!literal->value.empty())
                parts.push_back(add(typedtree::StringExpr { literal->value }, text, expr.range));
            continue;
        }
        auto const type = typeOf(*part);
        // The place of a value in parentheses is that of the value.
        auto const isOnly = node.parts.size() == 1;
        auto const inner = isText(type) && isOnly ? position : Position::Inner;
        auto const value = lower(*part, inner);
        parts.push_back(
            isText(type)
                ? value
                : callBuiltin(
                      "toText", { type }, { value }, text, part->range, isOnly ? position : Position::Inner));
    }
    if (parts.empty())
        return add(typedtree::StringExpr {}, text, expr.range);
    auto result = parts.front();
    for (auto const index: std::views::iota(std::size_t { 1 }, parts.size()))
        result = callBuiltin("concat",
                             {},
                             { result, parts[index] },
                             text,
                             expr.range,
                             index + 1 == parts.size() ? position : Position::Inner);
    return result;
}

ExprId Lowerer::visit(syntax::Expr const& expr, syntax::Index const& node, Position /*position*/)
{
    auto const list = lower(*node.base);
    auto const index = lower(*node.index);
    return add(typedtree::IndexExpr {}, typeOf(expr), expr.range, { list, index });
}

ExprId Lowerer::visit(syntax::Expr const& expr, syntax::Field const& node, Position position)
{
    if (targetOf(expr.id) != nullptr || _file.members.contains(expr.id))
        return finish(functionOf(expr), typeOf(expr), expr.range, position);
    if (node.access == syntax::FieldAccess::Optional)
        return lost(expr.range, not_lowered::OptionalFields);
    auto const base = typeOf(*node.base);
    if (typeAs<typedtree::RefType>(base) != nullptr)
        return add(typedtree::ReadRefExpr {}, typeOf(expr), expr.range, { lower(*node.base) });
    if (typeAs<typedtree::TupleType>(base) != nullptr)
        return tuplePart(expr, node);
    if (std::ranges::contains(CaseTestNames, std::string_view { node.name })
        && typeAs<typedtree::NamedType>(base) == nullptr)
        return lost(expr.range, not_lowered::CaseTests);
    return lost(expr.range, not_lowered::Fields);
}

ExprId Lowerer::tuplePart(syntax::Expr const& expr, syntax::Field const& node)
{
    auto const value = lower(*node.base);
    auto const type = typeOf(*node.base);
    auto const elements = typeAs<typedtree::TupleType>(type)->elements;
    auto const wanted = tupleIndex(node.name);
    auto const local = newLocal(typeOf(expr));
    auto parts = std::vector<PatternId> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, elements.size()))
        parts.push_back(_tree.addPattern(
            { .kind = index == wanted
                          ? typedtree::PatternKind { typedtree::BindPattern { .local = local, .name = {} } }
                          : typedtree::PatternKind { typedtree::WildcardPattern {} },
              .type = elements[index],
              .range = expr.range,
              .children = {} }));
    auto const tuple = _tree.addPattern({ .kind = typedtree::TuplePattern {},
                                          .type = type,
                                          .range = expr.range,
                                          .children = std::move(parts) });
    return takeApart(value, tuple, localAt(local, expr.range), expr.range);
}

// }}}
// {{{ Control flow

ExprId Lowerer::visit(syntax::Expr const& expr, syntax::If const& node, Position position)
{
    auto const type = typeOf(expr);
    auto parts = std::vector<std::pair<ExprId, ExprId>> {};
    for (auto const& branch: node.branches)
    {
        auto const condition = lower(*branch.condition);
        parts.emplace_back(condition, lower(*branch.body, position));
    }
    // Each `elif` is an `if` in the place of the `else` in front of it.
    auto const rangeOf = [&](std::size_t index) {
        return index == 0 ? expr.range : join(node.branches[index].range, expr.range);
    };
    auto result = node.otherwise ? lower(*node.otherwise, position) : unitAt(rangeOf(parts.size() - 1));
    for (auto const index: std::views::iota(std::size_t { 0 }, parts.size()) | std::views::reverse)
        result = add(
            typedtree::IfExpr {}, type, rangeOf(index), { parts[index].first, parts[index].second, result });
    return result;
}

ExprId Lowerer::visit(syntax::Expr const& expr, syntax::LetIn const& node, Position position)
{
    return block(std::span { &node.definition, 1 }, node.body.get(), expr.range, typeOf(expr), position);
}

ExprId Lowerer::visit(syntax::Expr const& expr, syntax::Block const& node, Position position)
{
    return block(node.statements, nullptr, expr.range, typeOf(expr), position);
}

// }}}

} // namespace endo::frontend
