// SPDX-License-Identifier: Apache-2.0
#include <iterator>
#include <optional>
#include <ranges>
#include <span>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/check/Lowerer.hpp>
#include <frontend/check/Lowering.hpp>
#include <frontend/check/RuleParts.hpp>
#include <frontend/check/RuleWalk.hpp>

/// Values that are lent for a change. In the tree, the function gets a `ref` that nobody else has: the caller
/// puts the value in, and when the call has returned, it takes the new one out. So a call that fails changes
/// nothing.
namespace endo::frontend
{

namespace
{
    [[nodiscard]] syntax::Expr const& withoutParens(syntax::Expr const& expr)
    {
        auto const* inner = &expr;
        while (auto const* const paren = std::get_if<syntax::Paren>(&inner->node))
            inner = paren->inner.get();
        return *inner;
    }

    /// @return The name in front of all fields.
    [[nodiscard]] syntax::Expr const& rootOf(syntax::Expr const& place)
    {
        auto const* inner = &withoutParens(place);
        while (auto const* const field = std::get_if<syntax::Field>(&inner->node))
            inner = &withoutParens(*field->base);
        return *inner;
    }

    /// Finds out whether a `?` can leave a function early.
    class EarlyExits: public RuleWalk
    {
      public:
        [[nodiscard]] static bool areIn(syntax::Expr const& body)
        {
            auto exits = EarlyExits {};
            exits.visit(body);
            return exits._areFound;
        }

        void found(syntax::Expr const& /*whole*/, syntax::Unary const& node)
        {
            _areFound = _areFound || node.op == syntax::UnaryOp::Propagate;
        }

      private:
        bool _areFound = false;
    };
} // namespace

ExprId Lowerer::lend(syntax::Expr const& place)
{
    auto const value = lower(place);
    auto const cell = newLocal(_tree.types().intern(typedtree::RefType { _tree.expr(value).type }));
    auto const argument = localAt(cell, place.range);
    _lent.emplace(argument, LentArgument { .place = &place, .cell = cell, .initial = value });
    return argument;
}

std::vector<Lowerer::LentArgument> Lowerer::takeLent(std::span<Given const> given)
{
    auto taken = std::vector<LentArgument> {};
    for (auto const& each: given)
        if (auto const lent = _lent.extract(each.value))
            taken.push_back(lent.mapped());
    return taken;
}

ExprId Lowerer::withLent(std::span<LentArgument const> arguments, ExprId call)
{
    auto const range = _tree.expr(call).range;
    auto const type = _tree.expr(call).type;
    auto statements = std::vector<ExprId> {};
    for (auto const& each: arguments)
    {
        auto const cell = add(typedtree::NewRefExpr {},
                              _body.locals.at(std::to_underlying(each.cell)).type,
                              each.place->range,
                              { each.initial });
        statements.push_back(
            add(typedtree::LetExpr { .local = each.cell, .name = {} }, _unit, each.place->range, { cell }));
    }
    auto writes = std::vector<ExprId> {};
    for (auto const& [index, each]: std::views::zip(std::views::iota(std::size_t { 0 }), arguments))
    {
        auto const* const root = targetOf(rootOf(*each.place).id);
        auto const changesAgain = std::ranges::any_of(arguments.subspan(index + 1), [&](auto const& other) {
            auto const* const otherRoot = targetOf(rootOf(*other.place).id);
            return root != nullptr && otherRoot != nullptr && *root == *otherRoot;
        });
        auto const value = add(typedtree::ReadRefExpr {},
                               _tree.expr(each.initial).type,
                               each.place->range,
                               { localAt(each.cell, each.place->range) });
        writes.push_back(
            store(*each.place, value, changesAgain ? FieldCheck::Later : FieldCheck::Now, each.place->range));
    }
    auto const hasEnd = std::ranges::any_of(
        arguments, [&](auto const& each) { return endingOf(_tree.expr(each.initial).type).has_value(); });
    if (hasEnd)
    {
        // If the call fails, it can have closed the old value already, and somebody has to close the new one.
        auto const last = writes.back();
        writes.pop_back();
        auto const cleanup = behind(std::move(writes), last);
        return behind(std::move(statements),
                      add(typedtree::TryFinallyExpr {}, type, range, { call, cleanup }));
    }
    auto const result = newLocal(type);
    statements.push_back(add(typedtree::LetExpr { .local = result, .name = {} }, _unit, range, { call }));
    std::ranges::copy(writes, std::back_inserter(statements));
    return behind(std::move(statements), localAt(result, range));
}

ExprId Lowerer::assignLocal(LocalId local, ExprId value, SourceRange range)
{
    auto const assignment = add(typedtree::AssignExpr { LocalRef { local } }, _unit, range, { value });
    auto const cell = _body.cells.find(local);
    if (cell == _body.cells.end())
        return assignment;
    return behind(std::vector { assignment },
                  add(typedtree::WriteRefExpr {},
                      _unit,
                      range,
                      { localAt(cell->second, range), localAt(local, range) }));
}

ExprId Lowerer::store(syntax::Expr const& place, ExprId value, FieldCheck check, SourceRange range)
{
    auto const& inner = withoutParens(place);
    auto const* const target = targetOf(inner.id);
    if (auto const* const field = target == nullptr ? std::get_if<syntax::Field>(&inner.node) : nullptr)
    {
        auto const type = typeOf(*field->base);
        leaveOutConditionOf(type);
        auto const whole =
            add(typedtree::UpdateRecordExpr { { field->name } }, type, range, { lower(*field->base), value });
        return store(*field->base, check == FieldCheck::Now ? checkedNew(whole) : whole, check, range);
    }
    if (auto const* const source = target == nullptr ? nullptr : std::get_if<LocalRef>(target))
    {
        auto const local = _body.names.at(source->local);
        auto const variable = _body.variables.find(source->local);
        auto const* const clauses = variable == _body.variables.end() ? nullptr : variable->second;
        return assignLocal(local, assignedValue(value, clauses, range), range);
    }
    if (auto const* const topLevel = target == nullptr ? nullptr : std::get_if<TopLevelRef>(target))
    {
        auto const& info = _topLevel.at(std::to_underlying(topLevel->binding));
        auto const assignment = add(
            typedtree::AssignExpr { *topLevel }, _unit, range, { assignedValue(value, info.clauses, range) });
        // Programs that are started from here on see the new value.
        return info.exportedAs.empty()
                   ? assignment
                   : behind({ assignment }, setVariable(*topLevel, typeOf(inner), range, Position::Inner));
    }
    return lost(range, not_lowered::LentPlace);
}

void Lowerer::addOldValues(std::vector<ExprId>& statements, syntax::Clauses const* clauses)
{
    if (clauses == nullptr || _promises == Promises::Proven)
        return;
    auto const look = [&](this auto const& self, syntax::Expr const& expr) -> void {
        auto const* const call = std::get_if<syntax::Call>(&expr.node);
        auto const* const function = call == nullptr ? nullptr : targetOf(call->callee->id);
        auto const* const builtin = function == nullptr ? nullptr : std::get_if<BuiltinRef>(function);
        if (builtin != nullptr && builtin->name == OldValue && call->arguments.size() == 1)
        {
            auto const value = lower(*call->arguments.front());
            auto const local = newLocal(_tree.expr(value).type);
            statements.push_back(
                add(typedtree::LetExpr { .local = local, .name = {} }, _unit, expr.range, { value }));
            _oldValues.insert_or_assign(expr.id, local);
            return;
        }
        std::visit(
            [&](auto const& node) {
                syntax::forEachChild(node, [&](auto const& child) {
                    if constexpr (std::is_same_v<std::remove_cvref_t<decltype(child)>, syntax::Expr>)
                        self(child);
                });
            },
            expr.node);
    };
    for (auto const& clause: clauses->conditions)
        if (clause.kind == syntax::ClauseKind::Ensures)
            look(*clause.condition);
}

ExprId Lowerer::givingBack(Parameters const& parameters,
                           FunctionParts const& function,
                           TypeId result,
                           std::function<ExprId(Position)> const& lowerBody)
{
    if (parameters.lent.empty())
        return lowerBody(Position::Tail);
    auto const range = function.body->range;
    auto statements = std::vector<ExprId> {};
    auto newValues = std::vector<ExprId> {};
    for (auto const& [cell, variable, name]: parameters.lent)
    {
        auto const place = name->range;
        auto const type = _body.locals.at(std::to_underlying(variable)).type;
        auto const value = add(typedtree::ReadRefExpr {}, type, place, { localAt(cell, place) });
        statements.push_back(add(typedtree::LetExpr { .local = variable,
                                                      .name = std::get<syntax::NamePattern>(name->node).name,
                                                      .isMutable = true },
                                 _unit,
                                 place,
                                 { value }));
        if (endingOf(type))
            _body.cells.insert_or_assign(variable, cell);
        newValues.push_back(add(
            typedtree::WriteRefExpr {}, _unit, range, { localAt(cell, range), localAt(variable, range) }));
    }
    addOldValues(statements, function.definition == nullptr ? nullptr : &function.definition->clauses);
    addOldValues(statements, function.clauses);
    auto const body = lowerBody(Position::Inner);
    if (EarlyExits::areIn(*function.body))
    {
        // A `?` gives the new values back, too.
        auto const last = newValues.back();
        newValues.pop_back();
        statements.push_back(
            add(typedtree::TryFinallyExpr {}, result, range, { body, behind(std::move(newValues), last) }));
        return add(typedtree::BlockExpr {}, result, range, std::move(statements));
    }
    auto const local = newLocal(result);
    statements.push_back(add(typedtree::LetExpr { .local = local, .name = {} }, _unit, range, { body }));
    std::ranges::copy(newValues, std::back_inserter(statements));
    statements.push_back(localAt(local, range));
    return add(typedtree::BlockExpr {}, result, range, std::move(statements));
}

} // namespace endo::frontend
