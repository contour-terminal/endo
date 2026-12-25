// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <charconv>
#include <format>
#include <ranges>

#include <frontend/check/Lowerer.hpp>
#include <frontend/check/NumberText.hpp>
#include <frontend/check/Quantities.hpp>
#include <frontend/syntax/Table.hpp>

/// Expressions other than operators and calls.
namespace endo::frontend
{

using typedtree::Primitive;

namespace
{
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
    auto const value = std::visit([&](auto const& node) { return visit(expr, node, position); }, expr.node);
    if (_ownership.ends.unnamed.contains(expr.id))
        _unnamed.insert(value);
    auto const name = _ownership.ends.handedOver.find(expr.id);
    return name == _ownership.ends.handedOver.end() ? value : handedOver(expr, name->second, value);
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
        return callBuiltin(quantityInfo(quantity).function, {}, { amount }, type, expr.range, position);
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
    if (auto const* const target = targetOf(expr.id);
        target != nullptr && std::holds_alternative<ConditionRef>(*target) && _clauseResult)
        return localAt(*_clauseResult, expr.range);
    if (auto const* const target = targetOf(expr.id);
        target != nullptr && isProperty(*target, syntax::AccessorKind::Get))
        return readProperty(expr, *target, position);
    return finish(functionOf(expr), typeOf(expr), expr.range, position);
}

ExprId Lowerer::visit(syntax::Expr const& expr, syntax::BuiltinName const& /*node*/, Position position)
{
    return finish(functionOf(expr), typeOf(expr), expr.range, position);
}

ExprId Lowerer::visit(syntax::Expr const& expr, syntax::ValueParameter const& node, Position position)
{
    auto const known = _body.values.find(node.name);
    if (known == _body.values.end())
        return unitAt(expr.range); // It has been reported, see checkValueParameters().
    auto const source = known->second;
    auto const value = localAt(source.local, expr.range);
    if (!source.equation)
        return value;
    return add(typedtree::CallDirectExpr { .target = *source.equation,
                                           .typeArguments = typeArgumentsOf(source.type),
                                           .position = position },
               typeOf(expr),
               expr.range,
               { value });
}

ExprId Lowerer::visit(syntax::Expr const& expr, syntax::ValueFulfils const& node, Position position)
{
    auto const* const target = targetOf(node.type);
    auto const* const name = target == nullptr ? nullptr : std::get_if<TypeRef>(target);
    auto const condition = name == nullptr ? std::nullopt : conditionFunction(name->module, name->name);
    if (!condition && name != nullptr)
    {
        auto const* const others =
            findConditions({ .module = name->module.empty() ? _declarations.ownModule() : name->module,
                             .name = name->name,
                             .arguments = {} });
        // A type of an earlier command can depend on values and have no condition.
        if (others != nullptr && others->empty())
            return add(typedtree::BoolExpr { true }, primitive(typedtree::Primitive::Bool), expr.range);
    }
    if (!condition || condition->arity != node.values.size() + 1)
        return lost(expr.range, not_lowered::ValuesOfType);
    auto const value = lower(*node.value);
    auto children = std::vector<ExprId> { value };
    for (auto const& each: node.values)
        children.push_back(lower(*each));
    return add(typedtree::CallDirectExpr { .target = condition->target,
                                           .typeArguments = typeArgumentsOf(node.type),
                                           .position = position },
               primitive(typedtree::Primitive::Bool),
               expr.range,
               std::move(children));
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
    return lambda(partsOf(node, nullptr), typeOf(expr), expr.range);
}

ExprId Lowerer::visit(syntax::Expr const& expr, syntax::PlaceholderLambda const& node, Position /*position*/)
{
    auto const type = typeOf(expr);
    return lambda(type, expr.range, [&] {
        leaveOut(clausesOf({ .body = node.body.get() }));
        auto const* const function = typeAs<typedtree::FunctionType>(type);
        auto const parameter = function == nullptr ? _unit : function->parameter;
        auto const local = newLocal(parameter);
        _placeholders.push_back(local);
        // It is a function of its own, also for `?`.
        auto const body = within({ .target = {}, .type = resultOf(type, 1) },
                                 [&] { return lower(*node.body, Position::Tail); });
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
    return node.lending ? lend(*node.inner) : lower(*node.inner, position);
}

ExprId Lowerer::visit(syntax::Expr const& expr, syntax::Tuple const& node, Position /*position*/)
{
    auto parts = std::vector<syntax::Expr const*> {};
    for (auto const& element: node.elements)
        parts.push_back(element.get());
    return gathered(parts, [&](std::vector<ExprId> values) {
        return add(typedtree::TupleExpr {}, typeOf(expr), expr.range, std::move(values));
    });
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
    return callBuiltin(node.step ? CalledFunction { "rangeStep" } : CalledFunction { "range" },
                       { element },
                       std::move(bounds),
                       type,
                       range,
                       position);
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
        parts.push_back(toText(value, part->range, isOnly ? position : Position::Inner));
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
    return withKnown(add(typedtree::IndexExpr {}, typeOf(expr), expr.range, { list, index }), expr.id);
}

ExprId Lowerer::visit(syntax::Expr const& expr, syntax::Field const& node, Position position)
{
    if (node.access == syntax::FieldAccess::Optional)
        return optionalField(expr, node, position);
    auto const* const target = targetOf(expr.id);
    if (target != nullptr && isProperty(*target, syntax::AccessorKind::Get))
        return readProperty(expr, *target, position);
    if (target != nullptr || _file.members.contains(expr.id))
        return finish(functionOf(expr), typeOf(expr), expr.range, position);
    return withKnown(member(lower(*node.base), node.name, typeOf(expr), expr.range), expr.id);
}

ExprId Lowerer::member(ExprId value, std::string const& name, TypeId type, SourceRange range)
{
    auto const base = _tree.expr(value).type;
    if (typeAs<typedtree::RefType>(base) != nullptr)
        return add(typedtree::ReadRefExpr {}, type, range, { value });
    if (typeAs<typedtree::TupleType>(base) != nullptr)
        return tuplePart(value, name, range);
    if (isWrapped(base) && isCaseTest(name))
        return caseTest(value, name, range);
    return add(typedtree::FieldExpr { name }, type, range, { value });
}

std::size_t Lowerer::tupleIndex(std::string_view name)
{
    if (auto const* const known = syntax::findRow(TupleParts, name, &TuplePart::name))
        return known->index;
    auto index = std::size_t { 0 };
    std::from_chars(name.data(), name.data() + name.size(), index);
    return index;
}

ExprId Lowerer::tuplePart(ExprId value, std::string_view name, SourceRange range)
{
    auto const type = _tree.expr(value).type;
    auto const elements = typeAs<typedtree::TupleType>(type)->elements;
    auto const wanted = tupleIndex(name);
    auto const local = newLocal(elements.at(wanted));
    auto parts = std::vector<PatternId> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, elements.size()))
        parts.push_back(index == wanted ? bindingOf(local, range) : wildcardAt(elements[index], range));
    auto const tuple = addPattern(typedtree::TuplePattern {}, type, range, std::move(parts));
    return takeApart(value, tuple, localAt(local, range), range);
}

ExprId Lowerer::withFields(syntax::Expr const* base,
                           std::span<syntax::FieldInit const> fields,
                           std::function<ExprId(std::vector<std::string>, std::vector<ExprId>)> const& make)
{
    auto names = std::vector<std::string> {};
    auto parts = std::vector<syntax::Expr const*> {};
    if (base != nullptr)
        parts.push_back(base);
    for (auto const& field: fields)
    {
        names.push_back(field.name);
        parts.push_back(field.value.get());
    }
    return gathered(parts,
                    [&](std::vector<ExprId> values) { return make(std::move(names), std::move(values)); });
}

ExprId Lowerer::visit(syntax::Expr const& expr, syntax::Record const& node, Position /*position*/)
{
    auto const type = typeOf(expr);
    leaveOutConditionOf(type);
    return withFields({}, node.fields, [&](std::vector<std::string> names, std::vector<ExprId> values) {
        return checkedNew(
            add(typedtree::RecordExpr { std::move(names) }, type, expr.range, std::move(values)));
    });
}

ExprId Lowerer::visit(syntax::Expr const& expr, syntax::Update const& node, Position /*position*/)
{
    auto const type = typeOf(expr);
    leaveOutConditionOf(type);
    return withFields(
        node.base.get(), node.fields, [&](std::vector<std::string> names, std::vector<ExprId> values) {
            return checkedNew(
                add(typedtree::UpdateRecordExpr { std::move(names) }, type, expr.range, std::move(values)));
        });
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

std::vector<typedtree::Arm> Lowerer::armsOf(std::span<syntax::Arm const> arms, Position position)
{
    auto result = std::vector<typedtree::Arm> {};
    for (auto const& arm: arms)
    {
        auto const parts = pattern(*arm.pattern);
        auto const guard =
            arm.guard ? std::optional { behindKnown(*arm.pattern, lower(*arm.guard)) } : std::nullopt;
        auto const body = finishing(
            namesOf(*arm.pattern), typeOf(*arm.body), arm.body->range, position, [&](Position inner) {
                return behindKnown(*arm.pattern, closing(*arm.body, cleanupOf(arm), inner));
            });
        result.push_back({ .pattern = parts, .guard = guard, .body = body });
    }
    return result;
}

ExprId Lowerer::visit(syntax::Expr const& expr, syntax::Match const& node, Position position)
{
    auto const subject = lower(*node.subject);
    auto arms = armsOf(node.arms, position);
    return add(typedtree::MatchExpr { std::move(arms) }, typeOf(expr), expr.range, { subject });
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
