// SPDX-License-Identifier: Apache-2.0
#include <core/Overloaded.hpp>

#include <optional>
#include <ranges>
#include <span>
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
    if (endOf(name) != OwnerEnds::Holds::Maybe)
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
    if (_partAtHand == expr.id)
    {
        _pending.emplace(value, flag->second);
        return value;
    }
    return behind(std::vector { setFlag(flag->second, false, expr.range) }, value);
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
    // The new value comes first, since it can need the old one, and can fail. The old one is closed last:
    // that can fail too, and then the name has to have the new one.
    auto const let = [&](ExprId content) {
        auto const local = newLocal(_tree.expr(content).type);
        return std::pair {
            local, add(typedtree::LetExpr { .local = local, .name = {} }, _unit, range, { content })
        };
    };
    auto const [given, makeNew] = let(value);
    auto const [old, keepOld] = let(visit(name, std::get<syntax::Name>(name.node), Position::Inner));
    auto statements = std::vector { makeNew, keepOld };
    auto const flag = _flags.find(pattern);
    auto had = std::optional<LocalId> {};
    if (flag != _flags.end())
    {
        auto const truth = primitive(typedtree::Primitive::Bool);
        auto const [local, keepFlag] = let(std::visit(
            [&]<typename Target>(Target const& target) {
                if constexpr (std::is_same_v<Target, LocalRef>)
                    return localAt(target.local, range);
                else
                    return add(
                        typedtree::TopLevelExpr { .target = target, .typeArguments = {} }, truth, range);
            },
            flag->second));
        statements.push_back(keepFlag);
        had = local;
    }
    statements.push_back(assign(localAt(given, range)));
    if (flag != _flags.end())
        statements.push_back(setFlag(flag->second, true, range));
    auto const end =
        add(typedtree::CallDirectExpr { .target = *close,
                                        .typeArguments = typeAs<typedtree::NamedType>(type)->arguments,
                                        .position = Position::Inner },
            _unit,
            range,
            { localAt(old, range) });
    auto const last =
        had ? add(typedtree::IfExpr {}, _unit, range, { localAt(*had, range), end, unitAt(range) }) : end;
    return behind(std::move(statements), last);
}

std::optional<typedtree::Target> Lowerer::endingOf(TypeId type)
{
    auto const* const named = typeAs<typedtree::NamedType>(type);
    auto const* const kind = named == nullptr ? nullptr : _declarations.kindOf(*named);
    return kind == nullptr || kind->rules == FinishingRules::Resources ? std::nullopt
                                                                       : _uses.closingFunctionOf(type);
}

ExprId Lowerer::lowerPart(syntax::Expr const& expr)
{
    auto const* inner = &expr;
    while (auto const* const paren = std::get_if<syntax::Paren>(&inner->node))
    {
        if (paren->lending)
            break;
        inner = paren->inner.get();
    }
    auto const outside = std::exchange(_partAtHand, inner->id);
    auto const value = lower(expr);
    _partAtHand = outside;
    return value;
}

bool Lowerer::hasOwner(ExprId value) const
{
    auto const& expr = _tree.expr(value);
    return std::visit(core::Overloaded {
                          [](typedtree::LocalExpr const&) { return true; },
                          [](typedtree::TopLevelExpr const&) { return true; },
                          [](typedtree::ImportExpr const&) { return true; },
                          [&](typedtree::FieldExpr const&) { return hasOwner(expr.children.front()); },
                          [](auto const&) { return false; },
                      },
                      expr.kind);
}

void Lowerer::protect(std::span<ExprId*> values, Protected& result)
{
    auto const canFail = [&](ExprId value) {
        return !usesOfConstant(value).has_value();
    };
    auto flags = std::vector<Flag> {};
    auto endings = std::vector<std::optional<typedtree::Target>> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, values.size()))
    {
        auto const isPending = _pending.contains(*values[index]);
        auto const later = values.subspan(index + 1);
        // One that is lent has an owner, who closes it. A name that is given away is pending.
        auto const needsEnd =
            !isPending && !hasOwner(*values[index])
            && std::ranges::any_of(later, [&](ExprId const* value) { return canFail(*value); });
        endings.push_back(needsEnd ? endingOf(_tree.expr(*values[index]).type) : std::nullopt);
        if (isPending)
            flags.push_back(_pending.at(*values[index]));
    }
    auto const isUnnamed = [&](ExprId const* value) {
        return _unnamed.contains(*value);
    };
    if (flags.empty() && std::ranges::none_of(endings, [](auto const& each) { return each.has_value(); })
        && std::ranges::none_of(values, isUnnamed))
        return;

    auto const truth = primitive(typedtree::Primitive::Bool);
    for (auto const& [value, close]: std::views::zip(values, endings))
    {
        _pending.erase(*value);
        auto const range = _tree.expr(*value).range;
        if (_unnamed.erase(*value) > 0)
        {
            // Nobody takes it over, so it always ends here.
            auto const type = _tree.expr(*value).type;
            auto const local = newLocal(type);
            result.before.push_back(
                add(typedtree::LetExpr { .local = local, .name = {} }, _unit, range, { *value }));
            result.cleanup.push_back({ .local = local, .close = _uses.closingFunctionOf(type).value() });
            *value = localAt(local, range);
            continue;
        }
        if (!close)
        {
            computeBefore(*value, result.before);
            continue;
        }
        auto const flag = newLocal(truth, true);
        result.before.push_back(add(typedtree::LetExpr { .local = flag, .name = {}, .isMutable = true },
                                    _unit,
                                    range,
                                    { add(typedtree::BoolExpr { true }, truth, range) }));
        auto const local = newLocal(_tree.expr(*value).type);
        result.before.push_back(
            add(typedtree::LetExpr { .local = local, .name = {} }, _unit, range, { *value }));
        result.cleanup.push_back({ .local = local, .close = *close, .when = flag });
        flags.emplace_back(LocalRef { flag });
        *value = localAt(local, range);
    }
    // From here on, nothing fails until somebody has them.
    for (auto const& flag: flags)
        result.before.push_back(setFlag(flag, false, _tree.expr(*values.back()).range));
}

ExprId Lowerer::behind(Protected before, ExprId last)
{
    if (before.cleanup.empty())
        return behind(std::move(before.before), last);
    auto const type = _tree.expr(last).type;
    auto const range = _tree.expr(last).range;
    before.before.push_back(last);
    return add(typedtree::BlockExpr { std::move(before.cleanup) }, type, range, std::move(before.before));
}

ExprId Lowerer::gathered(std::span<syntax::Expr const* const> parts,
                         std::function<ExprId(std::vector<ExprId>)> const& make)
{
    auto values = std::vector<ExprId> {};
    values.reserve(parts.size());
    for (auto const* const part: parts)
        values.push_back(lowerPart(*part));
    auto places = std::vector<ExprId*> {};
    for (auto& value: values)
        places.push_back(&value);
    auto before = Protected {};
    protect(places, before);
    return behind(std::move(before), make(std::move(values)));
}

ExprId Lowerer::finishing(std::span<syntax::Pattern const* const> names,
                          TypeId result,
                          SourceRange range,
                          Position position,
                          std::function<ExprId(Position)> const& lowerBody)
{
    auto statements = std::vector<ExprId> {};
    auto cleanup = std::vector<typedtree::LocalCleanup> {};
    for (auto const* const pattern: names)
    {
        auto const& name = *pattern;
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
    return add(typedtree::BlockExpr { std::move(cleanup) }, result, range, std::move(statements));
}

} // namespace endo::frontend
