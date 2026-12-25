// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <iterator>
#include <tuple>
#include <utility>
#include <variant>

#include <frontend/check/Lowerer.hpp>
#include <frontend/check/Quantities.hpp>
#include <frontend/syntax/Table.hpp>

/// Operators.
namespace endo::frontend
{

using typedtree::ArithOp;
using typedtree::CompareOp;

/// What an operator turns into.
struct Lowerer::OperatorInfo
{
    syntax::BinaryOp op;                                                            ///< The operator.
    ExprId (Lowerer::*lower)(syntax::Expr const&, syntax::Binary const&, Position); ///< Lowers it.
    std::variant<std::monostate, ArithOp, CompareOp> node; ///< The operator of its node, if it has one.
};

std::span<Lowerer::OperatorInfo const> Lowerer::operators()
{
    using enum syntax::BinaryOp;
    static constexpr auto Operators = std::to_array<OperatorInfo>({
        { .op = Assign, .lower = &Lowerer::assign },
        { .op = Pipe, .lower = &Lowerer::pipe },
        { .op = ComposeForward, .lower = &Lowerer::compose },
        { .op = ComposeBackward, .lower = &Lowerer::compose },
        { .op = Or, .lower = &Lowerer::logic },
        { .op = And, .lower = &Lowerer::logic },
        { .op = Cons, .lower = &Lowerer::cons },
        { .op = Append, .lower = &Lowerer::append },
        { .op = Equal, .lower = &Lowerer::comparison, .node = CompareOp::Eq },
        { .op = NotEqual, .lower = &Lowerer::comparison, .node = CompareOp::Ne },
        { .op = Less, .lower = &Lowerer::comparison, .node = CompareOp::Lt },
        { .op = LessEqual, .lower = &Lowerer::comparison, .node = CompareOp::Le },
        { .op = Greater, .lower = &Lowerer::comparison, .node = CompareOp::Gt },
        { .op = GreaterEqual, .lower = &Lowerer::comparison, .node = CompareOp::Ge },
        { .op = Add, .lower = &Lowerer::arithmetic, .node = ArithOp::Add },
        { .op = Subtract, .lower = &Lowerer::arithmetic, .node = ArithOp::Sub },
        { .op = Multiply, .lower = &Lowerer::arithmetic, .node = ArithOp::Mul },
        { .op = Divide, .lower = &Lowerer::arithmetic, .node = ArithOp::Div },
        { .op = Remainder, .lower = &Lowerer::arithmetic, .node = ArithOp::Mod },
        { .op = Power, .lower = &Lowerer::arithmetic, .node = ArithOp::Pow },
        { .op = Default, .lower = &Lowerer::defaultValue },
    });
    return Operators;
}

ExprId Lowerer::visit(syntax::Expr const& expr, syntax::Binary const& node, Position position)
{
    auto const* const info = syntax::findRow(operators(), node.op, &OperatorInfo::op);
    return (this->*info->lower)(expr, node, position);
}

ExprId Lowerer::visit(syntax::Expr const& expr, syntax::Unary const& node, Position /*position*/)
{
    switch (node.op)
    {
        case syntax::UnaryOp::Negate: {
            auto const operand = lower(*node.operand);
            return add(typedtree::NegateExpr {},
                       typeOf(expr),
                       expr.range,
                       { sameNumbers(operand, operand, typeOf(expr)).first });
        }
        case syntax::UnaryOp::Not:
            return add(typedtree::NotExpr {}, typeOf(expr), expr.range, { lower(*node.operand) });
        case syntax::UnaryOp::Propagate: break;
    }
    return valueOrExit(lower(*node.operand), expr.range);
}

ExprId Lowerer::arithmetic(syntax::Expr const& expr, syntax::Binary const& node, Position position)
{
    auto const left = lower(*node.left);
    auto const right = lower(*node.right);
    auto const type = typeOf(expr);
    if (isText(type))
        return callBuiltin("concat", {}, { left, right }, type, expr.range, position);
    auto const* const info = syntax::findRow(operators(), node.op, &OperatorInfo::op);
    auto const op = std::get<ArithOp>(info->node);
    auto const* const quantity = typeAs<typedtree::NamedType>(type);
    if (quantity == nullptr)
    {
        auto const [first, second] = sameNumbers(left, right, type);
        return add(typedtree::ArithExpr { op }, type, expr.range, { first, second });
    }

    // A size or time is a record with one number, and the arithmetic is that of the numbers. Its name is
    // read first, since the table of types can grow after that.
    auto const field =
        std::string { syntax::findRow(QuantityInfos, quantity->name, &QuantityInfo::type)->field };
    auto const number = primitive(typedtree::Primitive::I64);
    auto const numberOf = [&](ExprId operand) {
        auto const& known = _tree.expr(operand);
        auto const range = known.range;
        return known.type == number ? operand
                                    : add(typedtree::FieldExpr { field }, number, range, { operand });
    };
    auto const leftNumber = numberOf(left);
    auto const rightNumber = numberOf(right);
    auto const result = add(typedtree::ArithExpr { op }, number, expr.range, { leftNumber, rightNumber });
    return add(typedtree::RecordExpr { { field } }, type, expr.range, { result });
}

std::pair<ExprId, ExprId> Lowerer::sameNumbers(ExprId left, ExprId right, TypeId computed)
{
    auto const converted = [&](ExprId operand) {
        auto const& known = _tree.expr(operand);
        auto const range = known.range;
        return known.type == computed ? operand
                                      : add(typedtree::ConvertExpr {}, computed, range, { operand });
    };
    auto const first = converted(left);
    return { first, left == right ? first : converted(right) };
}

ExprId Lowerer::comparison(syntax::Expr const& expr, syntax::Binary const& node, Position /*position*/)
{
    auto left = lower(*node.left);
    auto right = lower(*node.right);
    // Only conditions mix whole numbers of different types.
    auto const isNumber = [&](ExprId id) {
        return typeAs<typedtree::PrimitiveType>(_tree.expr(id).type) != nullptr;
    };
    if (isNumber(left) && isNumber(right) && _tree.expr(left).type != _tree.expr(right).type)
        std::tie(left, right) = sameNumbers(left, right, primitive(typedtree::Primitive::BigInt));
    auto const* const info = syntax::findRow(operators(), node.op, &OperatorInfo::op);
    return add(typedtree::CompareExpr { std::get<CompareOp>(info->node) },
               typeOf(expr),
               expr.range,
               { left, right });
}

ExprId Lowerer::logic(syntax::Expr const& expr, syntax::Binary const& node, Position position)
{
    auto const left = lower(*node.left);
    auto const right = lower(*node.right, position);
    auto kind = node.op == syntax::BinaryOp::And ? typedtree::ExprKind { typedtree::AndExpr {} }
                                                 : typedtree::ExprKind { typedtree::OrExpr {} };
    return add(std::move(kind), typeOf(expr), expr.range, { left, right });
}

ExprId Lowerer::cons(syntax::Expr const& expr, syntax::Binary const& node, Position /*position*/)
{
    auto const head = lower(*node.left);
    auto const tail = lower(*node.right);
    return add(typedtree::CaseExpr { "::" }, typeOf(expr), expr.range, { head, tail });
}

ExprId Lowerer::append(syntax::Expr const& expr, syntax::Binary const& node, Position position)
{
    auto const left = lower(*node.left);
    auto const right = lower(*node.right);
    auto const type = typeOf(expr);
    auto const* const list = typeAs<typedtree::ListType>(type);
    auto const element = list == nullptr ? _unit : list->element;
    return callBuiltin("append", { element }, { left, right }, type, expr.range, position);
}

ExprId Lowerer::defaultValue(syntax::Expr const& expr, syntax::Binary const& node, Position position)
{
    auto const wrapped = lower(*node.left);
    auto const type = _tree.expr(wrapped).type;
    // Something that is not supported stands for a value of another type. It has been reported.
    if (!isWrapped(type))
        return wrapped;
    auto const value = newLocal(*contentOf(type, WrappedCase::Value));
    auto const isValue = casePattern(type, WrappedCase::Value, value, expr.range);
    auto const isOther = casePattern(type, WrappedCase::Other, {}, expr.range);
    auto const other = lower(*node.right, position);
    return add(typedtree::MatchExpr { {
                   { .pattern = isValue, .guard = {}, .body = localAt(value, expr.range) },
                   { .pattern = isOther, .guard = {}, .body = other },
               } },
               typeOf(expr),
               expr.range,
               { wrapped });
}

ExprId Lowerer::assign(syntax::Expr const& expr, syntax::Binary const& node, Position position)
{
    if (_file.resolved.withoutEffect.contains(expr.id))
        return unitAt(expr.range);
    auto const* const target = targetOf(node.left->id);
    if (target != nullptr && isProperty(*target, syntax::AccessorKind::Set))
        return writeProperty(expr, *target, *node.right, position);
    if (auto const* const source = target == nullptr ? nullptr : std::get_if<LocalRef>(target))
        if (auto const known = _body.names.find(source->local);
            known != _body.names.end() && _body.locals.at(std::to_underlying(known->second)).isMutable)
        {
            // The right side can define names, so nothing may point into `names` any more.
            auto const local = known->second;
            auto const variable = _body.variables.find(source->local);
            auto const value = assignedValue(lower(*node.right),
                                             variable == _body.variables.end() ? nullptr : variable->second,
                                             node.right->range);
            auto const assign = [&](ExprId given) {
                return assignLocal(local, given, expr.range);
            };
            auto const name = _ownership.ends.replaced.find(expr.id);
            return name == _ownership.ends.replaced.end()
                       ? assign(value)
                       : replacing(expr, *node.left, name->second, value, assign);
        }
    if (auto const* const topLevel = target == nullptr ? nullptr : std::get_if<TopLevelRef>(target);
        topLevel != nullptr && _topLevel.at(std::to_underlying(topLevel->binding)).isMutable)
    {
        auto const value = assignedValue(lower(*node.right),
                                         _topLevel.at(std::to_underlying(topLevel->binding)).clauses,
                                         node.right->range);
        auto const assign = [&](ExprId given) {
            return add(typedtree::AssignExpr { *topLevel }, _unit, expr.range, { given });
        };
        auto const name = _ownership.ends.replaced.find(expr.id);
        auto const assignment = name == _ownership.ends.replaced.end()
                                    ? assign(value)
                                    : replacing(expr, *node.left, name->second, value, assign);
        if (_topLevel.at(std::to_underlying(topLevel->binding)).exportedAs.empty())
            return assignment;
        // Programs that are started from here on see the new value.
        return behind({ assignment }, setVariable(*topLevel, typeOf(*node.left), expr.range, position));
    }

    if (auto const* const builtin = target == nullptr ? nullptr : std::get_if<BuiltinRef>(target))
        if (auto const* const shell = findShellProperty(builtin->name))
            return property(*shell, typeOf(*node.left), lower(*node.right), expr.range);

    if (auto const* const import = target == nullptr ? nullptr : std::get_if<ImportRef>(target);
        import != nullptr && isMutable(*import))
        return assignToEarlier(expr, node, *import, position);

    // Anything else is a `ref`, or its `.value`.
    auto const* reference = node.left.get();
    if (auto const* const field = std::get_if<syntax::Field>(&reference->node);
        field != nullptr && target == nullptr && !_file.members.contains(reference->id)
        && typeAs<typedtree::RefType>(typeOf(*field->base)) != nullptr)
        reference = field->base.get();
    else if (field != nullptr && target == nullptr && !_file.members.contains(reference->id)
             && typeAs<typedtree::RefType>(typeOf(*reference)) == nullptr)
        return store(*reference, lower(*node.right), FieldCheck::Now, expr.range);
    auto const cell = lower(*reference);
    auto const value = lower(*node.right);
    return add(typedtree::WriteRefExpr {}, _unit, expr.range, { cell, value });
}

bool Lowerer::isMutable(ImportRef const& target) const
{
    auto const* const module = _declarations.findModule(target.module);
    return module != nullptr && module->values.at(target.name).isMutable;
}

ExprId Lowerer::assignToEarlier(syntax::Expr const& expr,
                                syntax::Binary const& node,
                                ImportRef const& target,
                                Position position)
{
    if (_uses.import(target) == nullptr)
        return lost(expr.range, not_lowered::LargeTypes);
    auto given = lower(*node.right);
    if (auto const condition = conditionOf(target.module, typedtree::conditionOfVariable(target.name)))
        given = checkedValue(given, *condition, {}, node.right->range);
    auto const assignment = add(typedtree::AssignExpr { target }, _unit, expr.range, { given });
    auto const& known = _declarations.findModule(target.module)->values.at(target.name);
    if (known.visibility != syntax::Visibility::Exported)
        return assignment;
    // Programs that are started from here on see the new value.
    auto const name = writtenName(target.name);
    auto const value =
        add(typedtree::ImportExpr { .target = target, .typeArguments = {} }, typeOf(*node.left), expr.range);
    return behind({ assignment },
                  setVariable(std::string { name.substr(name.rfind('.') + 1) }, value, expr.range, position));
}

ExprId Lowerer::pipe(syntax::Expr const& expr, syntax::Binary const& node, Position position)
{
    auto const value = lowerPart(*node.left);
    auto application = applicationOf(*node.right);
    give(application, value);
    // It is computed before all that stands behind the `|>`.
    std::ranges::rotate(application.given, application.given.end() - 1);
    // The call stands for what is behind the `|>`: that is what fails, and where a debugger is.
    return finish(std::move(application), typeOf(expr), node.right->range, position);
}

ExprId Lowerer::compose(syntax::Expr const& expr, syntax::Binary const& /*node*/, Position /*position*/)
{
    // All functions of a chain, in the order in which they are written.
    struct Stage
    {
        Application application;
        SourceRange range;
        TypeId type;
    };

    auto before = std::vector<ExprId> {};
    auto const stagesOf = [&](this auto const& self, syntax::Expr const& part) -> std::vector<Stage> {
        if (auto const* const paren = std::get_if<syntax::Paren>(&part.node))
            return self(*paren->inner);
        auto const* const chain = std::get_if<syntax::Binary>(&part.node);
        auto const isForward = chain != nullptr && chain->op == syntax::BinaryOp::ComposeForward;
        if (!isForward && (chain == nullptr || chain->op != syntax::BinaryOp::ComposeBackward))
        {
            auto stage =
                Stage { .application = applicationOf(part), .range = part.range, .type = typeOf(part) };
            for (auto& given: stage.application.given)
                computeBefore(given.value, before);
            auto result = std::vector<Stage> {};
            result.push_back(std::move(stage));
            return result;
        }
        auto left = self(*chain->left);
        auto right = self(*chain->right);
        auto& first = isForward ? left : right;
        std::ranges::move(isForward ? right : left, std::back_inserter(first));
        return std::move(first);
    };
    auto stages = stagesOf(expr);

    auto const type = typeOf(expr);
    auto const result = lambda(type, expr.range, [&] {
        auto const* const function = typeAs<typedtree::FunctionType>(type);
        auto const parameter = function == nullptr ? _unit : function->parameter;
        auto const local = newLocal(parameter);
        auto value = localAt(local, expr.range);
        for (auto& stage: stages)
        {
            for (auto const& given: stage.application.given)
                noteUses(given.value);
            give(stage.application, value);
            auto const isLast = &stage == &stages.back();
            value = finish(std::move(stage.application),
                           resultOf(stage.type, 1),
                           stage.range,
                           isLast ? Position::Tail : Position::Inner);
        }
        return std::pair { std::vector { typedtree::Param { .local = local, .name = {}, .type = parameter } },
                           value };
    });
    return behind(std::move(before), result);
}

} // namespace endo::frontend
