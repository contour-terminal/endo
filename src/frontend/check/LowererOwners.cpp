// SPDX-License-Identifier: Apache-2.0
#include <optional>
#include <ranges>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/check/Lowerer.hpp>

/// The end of a name that has a value with one owner.
namespace endo::frontend
{

std::optional<OwnerEnds::Holds> Lowerer::endOf(syntax::Pattern const& name) const
{
    auto const known = _ownership.ends.names.find(name.id);
    return known == _ownership.ends.names.end() ? std::nullopt : std::optional { known->second };
}

ExprId Lowerer::setFlag(Flag const& flag, bool hasValue, SourceRange range)
{
    auto const value = add(typedtree::BoolExpr { hasValue }, primitive(typedtree::Primitive::Bool), range);
    return std::visit(
        [&](auto const& target) { return add(typedtree::AssignExpr { target }, _unit, range, { value }); },
        flag);
}

std::optional<LocalId> Lowerer::addFlag(syntax::Pattern const& name, std::vector<ExprId>& statements)
{
    auto const lent = _ownership.ends.lent.find(name.id);
    auto const isMaybeGone = lent != _ownership.ends.lent.end() && lent->second == OwnerEnds::Holds::Maybe;
    if (!isMaybeGone && endOf(name) != OwnerEnds::Holds::Maybe)
        return std::nullopt;
    auto const truth = primitive(typedtree::Primitive::Bool);
    auto const local = newLocal(truth, true);
    auto const value = add(typedtree::BoolExpr { true }, truth, name.range);
    statements.push_back(add(
        typedtree::LetExpr { .local = local, .name = {}, .isMutable = true }, _unit, name.range, { value }));
    _flags.insert_or_assign(name.id, LocalRef { local });
    return local;
}

std::optional<typedtree::BindingId> Lowerer::addTopFlag(syntax::Pattern const& name)
{
    if (endOf(name) != OwnerEnds::Holds::Maybe)
        return std::nullopt;
    auto const number = static_cast<uint32_t>(_file.resolved.bindings.size()) + _topFlagCount++;
    auto const binding = typedtree::BindingId { number };
    auto const value = add(typedtree::BoolExpr { true }, primitive(typedtree::Primitive::Bool), name.range);
    _main.push_back(add(typedtree::InitTopLevelExpr { binding }, _unit, name.range, { value }));
    _flags.insert_or_assign(name.id, TopLevelRef { binding });
    return binding;
}

ExprId Lowerer::handedOver(syntax::Expr const& expr, syntax::NodeId name, ExprId value)
{
    auto const flag = _flags.find(name);
    if (flag == _flags.end())
        return value;
    return behind({ setFlag(flag->second, false, expr.range) }, value);
}

ExprId Lowerer::replacing(syntax::Expr const& expr,
                          syntax::Expr const& name,
                          syntax::NodeId pattern,
                          ExprId value,
                          std::function<ExprId(ExprId)> const& assign)
{
    auto const range = expr.range;
    auto const type = _tree.expr(value).type;
    auto const close = _uses.closingFunctionOf(type);
    if (!close)
        return assign(value);
    // The new value comes first, since it can need the old one, and can fail.
    auto const local = newLocal(type);
    auto statements =
        std::vector { add(typedtree::LetExpr { .local = local, .name = {} }, _unit, range, { value }) };
    auto const flag = _flags.find(pattern);
    auto const old = visit(name, std::get<syntax::Name>(name.node), Position::Inner);
    auto end =
        add(typedtree::CallDirectExpr { .target = *close, .typeArguments = {}, .position = Position::Inner },
            _unit,
            range,
            { old });
    if (flag != _flags.end())
    {
        auto const truth = primitive(typedtree::Primitive::Bool);
        auto const holds = std::visit(
            [&]<typename Target>(Target const& target) {
                if constexpr (std::is_same_v<Target, LocalRef>)
                    return localAt(target.local, range);
                else
                    return add(
                        typedtree::TopLevelExpr { .target = target, .typeArguments = {} }, truth, range);
            },
            flag->second);
        end = add(typedtree::IfExpr {}, _unit, range, { holds, end, unitAt(range) });
    }
    statements.push_back(end);
    auto const assignment = assign(localAt(local, range));
    if (flag == _flags.end())
        return behind(std::move(statements), assignment);
    statements.push_back(assignment);
    return behind(std::move(statements), setFlag(flag->second, true, range));
}

ExprId Lowerer::finishingParameters(FunctionParts const& function,
                                    TypeId result,
                                    Position position,
                                    std::function<ExprId(Position)> const& lowerBody)
{
    auto statements = std::vector<ExprId> {};
    auto cleanup = std::vector<typedtree::LocalCleanup> {};
    for (auto const& parameter: function.parameters)
    {
        auto const& name = *parameter.pattern;
        auto const* const target = targetOf(name.id);
        if (!endOf(name) || target == nullptr)
            continue;
        auto const source = std::get<LocalRef>(*target).local;
        auto const given = _body.names.at(source);
        auto const type = typeOf(name);
        auto const close = _uses.closingFunctionOf(type);
        if (!close)
            continue;
        // A block closes only what it binds itself.
        auto const flag = addFlag(name, statements);
        auto const local = newLocal(type);
        statements.push_back(
            add(typedtree::LetExpr { .local = local, .name = std::get<syntax::NamePattern>(name.node).name },
                _unit,
                name.range,
                { localAt(given, name.range) }));
        _body.names.insert_or_assign(source, local);
        cleanup.push_back({ .local = local, .close = *close, .when = flag });
    }
    if (cleanup.empty())
        return lowerBody(position);
    statements.push_back(lowerBody(Position::Inner));
    return add(
        typedtree::BlockExpr { std::move(cleanup) }, result, function.body->range, std::move(statements));
}

} // namespace endo::frontend
