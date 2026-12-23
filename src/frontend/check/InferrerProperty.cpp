// SPDX-License-Identifier: Apache-2.0
#include <format>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <frontend/check/Inferrer.hpp>

/// Properties, and values that are environment variables.
namespace endo::frontend
{

namespace
{
    using typedtree::Primitive;
}

void Inferrer::checkAccessor(syntax::Accessor const& accessor, Head const& head)
{
    auto const& function = accessor.function;
    auto const unit = primitive(Primitive::Unit);
    if (accessor.kind == syntax::AccessorKind::Get)
    {
        // The parser has reported any other parameter.
        if (!_unifier.unify(head.parameters.front(), unit))
            _unifier.giveUp(head.parameters.front());
        return;
    }
    if (_unifier.unify(head.result, unit))
        return;
    auto write = TermWriter { _unifier };
    _errors.report(function.target->range,
                   std::format("'set' gives no value, but its type is {}", write(head.result)),
                   "remove the type");
    _unifier.giveUp(head.result);
}

void Inferrer::visit(syntax::Stmt const& /*statement*/, syntax::PropertyDecl const& property)
{
    auto const firstNumber = _unifier.numberCount();
    ++_level;
    // One for both, so that 'a is the same type in them.
    _tickNames.push_back({ .level = _level, .types = {}, .values = {} });
    auto heads = std::vector<Head> {};
    for (auto const& accessor: property.accessors)
    {
        heads.push_back(headOf(accessor.function));
        // It is missing after an error of the parser.
        if (heads.back().parameters.empty())
            heads.back().parameters.push_back(_unifier.any());
        checkAccessor(accessor, heads.back());
    }

    // What `get` gives is what `set` takes, so that a program can write back what it has read.
    auto type = fresh();
    auto const valueOfAccessor = [](syntax::Accessor const& accessor, Head const& head) {
        return accessor.kind == syntax::AccessorKind::Get ? head.result : head.parameters.front();
    };
    for (auto const& [accessor, head]: std::views::zip(property.accessors, heads))
    {
        auto const value = valueOfAccessor(accessor, head);
        if (_unifier.unify(type, value))
            continue;
        auto const isSetter = accessor.kind == syntax::AccessorKind::Set;
        auto write = TermWriter { _unifier };
        _errors.report(accessor.function.target->range,
                       std::format("'set' takes {}, but 'get' gives {}",
                                   write(isSetter ? value : type),
                                   write(isSetter ? type : value)),
                       "give both the same type");
        type = _unifier.any();
    }
    for (auto const& [accessor, head]: std::views::zip(property.accessors, heads))
        inferBody(accessor.function,
                  head,
                  accessor.kind == syntax::AccessorKind::Set ? ResultChoice::Fixed : ResultChoice::Free);
    _tickNames.pop_back();
    --_level;
    _unifier.settleNumbers(firstNumber, _level);

    if (_unifier.isTooLarge(type))
    {
        _errors.tooLarge(property.name.range);
        _unifier.giveUp(type);
        type = _unifier.any();
    }
    // It is used like a value, so it is not generic either.
    type = withoutTickNames(property.accessors.front().function.target->range, type);
    _unifier.moveOut(type, _level);
    for (auto const& [accessor, head]: std::views::zip(property.accessors, heads))
    {
        auto const node = accessor.function.target->id;
        _unifier.moveOut(head.type, _level);
        _result.typeOf[std::to_underlying(node)] = head.type;
        auto const isSetter = accessor.kind == syntax::AccessorKind::Set;
        define(node,
               { .scheme = { .type = type, .variables = {} },
                 .mutability = isSetter ? Mutability::Mutable : Mutability::Fixed,
                 .fixedArguments = {},
                 .open = {} });
    }
}

void Inferrer::checkExported(syntax::Pattern const& pattern, TermId type)
{
    checkTextual(pattern.range, type, { .what = "an exported value", .hint = "" });
}

void Inferrer::checkTextual(SourceRange range, TermId type, Textual const& textual)
{
    auto const plain = _aliases.plain(type);
    auto const kind = _unifier.kind(plain);
    if (kind == TermKind::Any || _unifier.isNumber(plain) || _unifier.is(plain, Primitive::Str)
        || _unifier.is(plain, Primitive::Bool))
        return;
    if (kind == TermKind::Variable)
    {
        _errors.report(range, "the type of this is not known", "add a type annotation, as in (x: str)");
    }
    else
    {
        auto const conversion =
            std::string_view { kind == TermKind::Function ? "" : "convert it with 'toText'" };
        auto write = TermWriter { _unifier };
        _errors.report(
            range,
            std::format("{} must be a text, a truth value or a number, got {}", textual.what, write(type)),
            std::string { textual.hint.empty() ? conversion : textual.hint });
    }
    _unifier.giveUp(type);
}

} // namespace endo::frontend
