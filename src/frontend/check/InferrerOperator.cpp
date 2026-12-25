// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>

#include <frontend/check/HeldTypes.hpp>
#include <frontend/check/Inferrer.hpp>
#include <frontend/check/NumberText.hpp>
#include <frontend/check/PropertyHints.hpp>
#include <frontend/syntax/Table.hpp>

/// Operators.
namespace endo::frontend
{

namespace
{
    using typedtree::Primitive;

    /// @return A number or plain text as it is written; otherwise a name that stands for it.
    [[nodiscard]] std::string asWritten(syntax::Expr const& expr, std::string_view otherwise)
    {
        constexpr auto MaxLength = std::size_t { 20 };
        auto const& value = valueOf(expr);
        if (auto const* const number = std::get_if<syntax::NumberLit>(&value.node);
            number != nullptr && !number->unit && !number->text.starts_with('-'))
            return number->text;
        auto const* const text = std::get_if<syntax::StringLit>(&value.node);
        auto const isPlain = text != nullptr && text->value.size() <= MaxLength
                             && std::ranges::all_of(text->value, [](char character) {
                                    return character >= ' ' && character <= '~'
                                           && !std::string_view { "\"\\$`" }.contains(character);
                                });
        return isPlain ? std::format("\"{}\"", text->value) : std::string { otherwise };
    }
} // namespace

/// How the types of an operator are found.
struct Inferrer::OperatorInfo
{
    syntax::BinaryOp op;                                                         ///< The operator.
    std::string_view sign;                                                       ///< How it is written.
    void (Inferrer::*infer)(syntax::Expr const&, syntax::Binary const&, TermId); ///< Finds its types.
};

std::span<Inferrer::OperatorInfo const> Inferrer::operators()
{
    using enum syntax::BinaryOp;
    static constexpr auto Operators = std::to_array<OperatorInfo>({
        { .op = Assign, .sign = "<-", .infer = &Inferrer::assign },
        { .op = Pipe, .sign = "|>", .infer = &Inferrer::pipe },
        { .op = ComposeForward, .sign = ">>", .infer = &Inferrer::compose },
        { .op = ComposeBackward, .sign = "<<", .infer = &Inferrer::compose },
        { .op = Or, .sign = "||", .infer = &Inferrer::logic },
        { .op = And, .sign = "&&", .infer = &Inferrer::logic },
        { .op = Cons, .sign = "::", .infer = &Inferrer::cons },
        { .op = Append, .sign = "@", .infer = &Inferrer::append },
        { .op = Equal, .sign = "==", .infer = &Inferrer::comparison },
        { .op = NotEqual, .sign = "!=", .infer = &Inferrer::comparison },
        { .op = Less, .sign = "<", .infer = &Inferrer::comparison },
        { .op = LessEqual, .sign = "<=", .infer = &Inferrer::comparison },
        { .op = Greater, .sign = ">", .infer = &Inferrer::comparison },
        { .op = GreaterEqual, .sign = ">=", .infer = &Inferrer::comparison },
        { .op = Add, .sign = "+", .infer = &Inferrer::arithmetic },
        { .op = Subtract, .sign = "-", .infer = &Inferrer::arithmetic },
        { .op = Multiply, .sign = "*", .infer = &Inferrer::arithmetic },
        { .op = Divide, .sign = "/", .infer = &Inferrer::arithmetic },
        { .op = Remainder, .sign = "%", .infer = &Inferrer::arithmetic },
        { .op = Power, .sign = "**", .infer = &Inferrer::arithmetic },
        { .op = Default, .sign = "?|", .infer = &Inferrer::defaultValue },
    });
    return Operators;
}

void Inferrer::visit(syntax::Expr const& expr, syntax::Binary const& node, TermId expected)
{
    auto const* const info = syntax::findRow(operators(), node.op, &OperatorInfo::op);
    (this->*info->infer)(expr, node, expected);
}

void Inferrer::visit(syntax::Expr const& expr, syntax::Unary const& node, TermId expected)
{
    switch (node.op)
    {
        case syntax::UnaryOp::Not:
            check(*node.operand, primitive(Primitive::Bool));
            give(expr, expected, primitive(Primitive::Bool));
            return;
        case syntax::UnaryOp::Negate: {
            auto const type = inferPlain(*node.operand);
            if (requireNumber(*node.operand, type, "-"))
                give(expr, expected, computedType(type));
            else
                giveUp(expr, expected);
            return;
        }
        case syntax::UnaryOp::Propagate: propagate(expr, node, expected); return;
    }
}

void Inferrer::giveUpOperand(syntax::Expr const& operand, TermId type)
{
    // In its own group, a recursive function has the type of its definition, which can have a mistake too.
    auto const* const target = targetOf(valueOf(operand).id);
    auto const* const definition = target == nullptr ? nullptr : definitionOf(*target);
    if (definition == nullptr || !definition->open)
        _unifier.giveUp(type);
}

bool Inferrer::requireNumber(syntax::Expr const& operand, TermId type, std::string_view sign)
{
    auto const number = freshNumber(AllNumbers);
    auto const result = _unifier.unify(type, number);
    if (result)
        return true;
    if (result.error().kind == UnifyError::Kind::NoNumber)
    {
        _errors.mismatch(operand, number, type, result.error());
    }
    else
    {
        auto write = TermWriter { _unifier };
        _errors.report(valueOf(operand).range, std::format("'{}' needs numbers, got {}", sign, write(type)));
    }
    giveUpOperand(operand, type);
    return false;
}

void Inferrer::wrongTextOperator(syntax::Expr const& expr, syntax::Binary const& node, std::string_view sign)
{
    auto const isLeftText =
        _unifier.is(_aliases.plain(*_result.typeOf[std::to_underlying(node.left->id)]), Primitive::Str);
    auto const& text = isLeftText ? *node.left : *node.right;
    auto const& other = isLeftText ? *node.right : *node.left;
    auto const isRepeat = node.op == syntax::BinaryOp::Multiply
                          && _unifier.isNumber(*_result.typeOf[std::to_underlying(other.id)]);
    _errors.report(expr.range,
                   std::format("'{}' needs numbers, got str", sign),
                   isRepeat ? std::format("use repeat {} {}", asWritten(other, "n"), asWritten(text, "s"))
                            : std::string {});
}

bool Inferrer::isWholeNumber(TermId type) const
{
    if (!_unifier.isNumber(type))
        return false;
    if (_unifier.kind(type) == TermKind::Variable)
        return (_unifier.state(type).numbers & Fractions) == 0;
    return !_unifier.is(type, Primitive::F64) && !_unifier.is(type, Primitive::F32);
}

bool Inferrer::standAlone(syntax::Binary const& node, TermId left, TermId right) const
{
    if (_conditions == 0 || !isWholeNumber(left) || !isWholeNumber(right))
        return false;
    // A number that is written there gets the type of the other side, if it fits in that.
    auto const takes = [&](syntax::Expr const& expr, TermId own, TermId other) {
        auto const* part = &expr;
        while (true)
        {
            auto const* const paren = std::get_if<syntax::Paren>(&part->node);
            auto const* const unary = std::get_if<syntax::Unary>(&part->node);
            if (paren != nullptr)
                part = paren->inner.get();
            else if (unary != nullptr && unary->op == syntax::UnaryOp::Negate)
                part = unary->operand.get();
            else
                break;
        }
        auto const* const number = std::get_if<syntax::NumberLit>(&part->node);
        return number != nullptr && _unifier.kind(own) == TermKind::Variable
               && (_unifier.kind(other) != TermKind::Primitive
                   || fits(number->text, _unifier.primitiveOf(other)));
    };
    return !takes(*node.left, left, right) && !takes(*node.right, right, left);
}

void Inferrer::arithmetic(syntax::Expr const& expr, syntax::Binary const& node, TermId expected)
{
    auto const* const info = syntax::findRow(operators(), node.op, &OperatorInfo::op);
    auto const left = inferPlain(*node.left);
    auto const right = inferPlain(*node.right);
    if (quantityArithmetic(expr, node, info->sign, left, right, expected))
        return;
    auto const text = primitive(Primitive::Str);
    if (_unifier.is(left, Primitive::Str) || _unifier.is(right, Primitive::Str))
    {
        if (node.op != syntax::BinaryOp::Add)
        {
            wrongTextOperator(expr, node, info->sign);
            giveUpOperand(*node.left, left);
            giveUpOperand(*node.right, right);
            giveUp(expr, expected);
            return;
        }
        auto const errorsBefore = _errors.count();
        auto const isWithNumber = _unifier.isNumber(left) || _unifier.isNumber(right);
        auto const& textSide = _unifier.is(left, Primitive::Str) ? *node.left : *node.right;
        give(*node.left, text, left);
        give(*node.right, text, right);
        if (_errors.count() == errorsBefore)
        {
            give(expr, expected, text);
            return;
        }
        // The output of a command is a text, and it can be meant as a number. A string is meant as a text.
        auto const* const name = std::get_if<syntax::Name>(&textSide.node);
        if (_errors.count() == errorsBefore + 1 && isWithNumber && name != nullptr)
            _errors.addToHint(std::format("to calculate, write (parseI64 {})?", name->name));
        giveUp(expr, expected);
        return;
    }

    // Both are looked at, so that each wrong one is reported.
    auto const isLeftNumber = requireNumber(*node.left, left, info->sign);
    auto const isRightNumber = requireNumber(*node.right, right, info->sign);
    if (!isLeftNumber || !isRightNumber)
    {
        giveUp(expr, expected);
        return;
    }
    if (standAlone(node, left, right))
    {
        give(expr, expected, primitive(Primitive::BigInt));
        return;
    }
    if (!_unifier.unify(left, right))
    {
        _errors.differentSides(expr, left, right);
        giveUp(expr, expected);
        return;
    }
    give(expr, expected, computedType(left));
}

void Inferrer::comparison(syntax::Expr const& expr, syntax::Binary const& node, TermId expected)
{
    using enum syntax::BinaryOp;
    auto const left = inferPlain(*node.left);
    auto const right = inferPlain(*node.right);
    if (auto const both = standAlone(node, left, right) ? std::optional { left } : _aliases.join(left, right))
    {
        limit(expr,
              *both,
              node.op == Equal || node.op == NotEqual ? TypeLimit::Comparable : TypeLimit::Ordered);
    }
    else
    {
        auto const isSame = _unifier.unify(left, right);
        if (isSame || isSame.error().kind == UnifyError::Kind::Mismatch)
            _errors.differentSides(expr, left, right);
        else
            _errors.mismatch(*node.right, left, right, isSame.error());
        giveUpOperand(*node.left, left);
        giveUpOperand(*node.right, right);
    }
    // Behind a mistake, it may not be meant as a comparison: `n requires n > 0` is a clause.
    if (_unifier.kind(_aliases.plain(left)) == TermKind::Any)
        giveUp(expr, expected);
    else
        give(expr, expected, primitive(Primitive::Bool));
}

void Inferrer::logic(syntax::Expr const& expr, syntax::Binary const& node, TermId expected)
{
    check(*node.left, primitive(Primitive::Bool));
    check(*node.right, primitive(Primitive::Bool));
    give(expr, expected, primitive(Primitive::Bool));
}

void Inferrer::assignProperty(syntax::Binary const& node, ShellProperty const& property)
{
    auto const type = infer(*node.left);
    auto const& value = valueOf(*node.right);
    auto const isText = std::holds_alternative<syntax::StringLit>(value.node)
                        || std::holds_alternative<syntax::Interpolation>(value.node);
    if (!isText || _unifier.is(type, Primitive::Str))
    {
        check(*node.right, type);
        return;
    }
    // Before there were types, all these were texts.
    std::ignore = infer(*node.right);
    auto write = TermWriter { _unifier };
    _errors.report(value.range,
                   std::format("expected {}, got str", write(type)),
                   hintForText(property, _catalogue, value));
}

bool Inferrer::canChange(TypeName const& record, std::string const& field) const
{
    if (record.module.empty())
        return _changingFields.contains({ record.name, field });
    return std::ranges::any_of(reachableModules(_imported), [&](ModuleInterface const* module) {
        auto const known = module->types.find(record.name);
        return module->name == record.module && known != module->types.end()
               && known->second.changingFields.contains(field);
    });
}

bool Inferrer::isChangingField(syntax::Expr const& place)
{
    auto const* expr = &place;
    auto hasField = false;
    while (true)
    {
        if (auto const* const paren = std::get_if<syntax::Paren>(&expr->node))
        {
            expr = paren->inner.get();
            continue;
        }
        if (auto const* const target = targetOf(expr->id))
        {
            auto const* const definition = definitionOf(*target);
            return hasField && definition != nullptr && definition->mutability == Mutability::Mutable;
        }
        auto const* const field = std::get_if<syntax::Field>(&expr->node);
        if (field == nullptr || field->access != syntax::FieldAccess::Direct)
            return false;
        auto const base =
            _unifier.resolve(_aliases.plain(*_result.typeOf[std::to_underlying(field->base->id)]));
        if (_unifier.kind(base) != TermKind::Named || !canChange(_unifier.nameOf(base), field->name))
            return false;
        hasField = true;
        expr = field->base.get();
    }
}

void Inferrer::assign(syntax::Expr const& expr, syntax::Binary const& node, TermId expected)
{
    auto const unit = primitive(Primitive::Unit);
    if (_file.withoutEffect.contains(expr.id))
    {
        give(expr, expected, unit);
        return;
    }
    auto const* const target = targetOf(node.left->id);
    if (auto const* const builtin = target == nullptr ? nullptr : std::get_if<BuiltinRef>(target))
        if (auto const* const known = _catalogue.findProperty(builtin->name))
        {
            assignProperty(node, known->property);
            give(expr, expected, unit);
            return;
        }
    auto const* const definition = target == nullptr ? nullptr : definitionOf(*target);
    auto const* const field = target == nullptr ? std::get_if<syntax::Field>(&node.left->node) : nullptr;
    auto const left = infer(*node.left);
    auto const isContent =
        field != nullptr
        && _unifier.kind(*_result.typeOf[std::to_underlying(field->base->id)]) == TermKind::Ref;
    if (isContent || (definition != nullptr && definition->mutability == Mutability::Mutable)
        || isChangingField(*node.left))
    {
        check(*node.right, left);
        give(expr, expected, unit);
        return;
    }

    auto const content = fresh();
    if (_unifier.unify(_aliases.plain(left), _unifier.make(TermKind::Ref, { content })))
    {
        check(*node.right, content);
        give(expr, expected, unit);
        return;
    }
    auto const* const import = target == nullptr ? nullptr : std::get_if<ImportRef>(target);
    if (import != nullptr && !isSession(import->module))
        _errors.report(node.left->range,
                       "another file cannot change this",
                       "write a function for it in the module, or make it a 'ref' there");
    else if (field != nullptr)
        _errors.report(node.left->range,
                       "a field cannot be changed",
                       "make a copy with another value, as in { p with x = 1 }");
    else
        _errors.report(
            node.left->range, "this cannot be changed", "define it with 'let mut', or make it a 'ref'");
    _unifier.giveUp(infer(*node.right));
    give(expr, expected, unit);
}

void Inferrer::pipe(syntax::Expr const& expr, syntax::Binary const& node, TermId expected)
{
    auto const value = infer(*node.left);
    _pipedInto.emplace(node.right->id, node.left.get());
    check(*node.right, _unifier.function(value, expected));
    std::ignore = expr;
}

void Inferrer::compose(syntax::Expr const& expr, syntax::Binary const& node, TermId expected)
{
    auto const isForward = node.op == syntax::BinaryOp::ComposeForward;
    auto const parameter = fresh();
    auto const between = fresh();
    auto const result = fresh();
    auto const type = _unifier.function(parameter, result);
    expect(expected, type);
    check(isForward ? *node.left : *node.right, _unifier.function(parameter, between));
    check(isForward ? *node.right : *node.left, _unifier.function(between, result));
    give(expr, expected, type);
}

void Inferrer::cons(syntax::Expr const& expr, syntax::Binary const& node, TermId expected)
{
    auto const element = elementOf(expected, TermKind::List);
    check(*node.left, element);
    checkRest(expr, node, _unifier.make(TermKind::List, { element }), expected);
}

void Inferrer::checkRest(syntax::Expr const& expr, syntax::Binary const& node, TermId list, TermId expected)
{
    auto const [both, actual] = inferNext(*node.right, list);
    if (!both)
        give(*node.right, list, actual);
    give(expr, expected, both.value_or(list));
}

void Inferrer::append(syntax::Expr const& expr, syntax::Binary const& node, TermId expected)
{
    auto const type = _unifier.make(TermKind::List, { elementOf(expected, TermKind::List) });
    check(*node.left, type);
    checkRest(expr, node, type, expected);
}

} // namespace endo::frontend
