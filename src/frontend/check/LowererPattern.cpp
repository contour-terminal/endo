// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <format>
#include <iterator>
#include <ranges>
#include <set>
#include <string>
#include <utility>

#include <frontend/check/Lowerer.hpp>
#include <frontend/check/NumberText.hpp>
#include <frontend/check/Quantities.hpp>
#include <frontend/syntax/LostNames.hpp>

/// Patterns.
namespace endo::frontend
{

using typedtree::Primitive;

std::vector<syntax::Pattern const*> Lowerer::namesOf(syntax::Pattern const& pattern)
{
    auto seen = std::set<std::string_view> {};
    auto names = std::vector<syntax::Pattern const*> {};
    syntax::forEachName(pattern, [&](syntax::Pattern const& name) {
        if (seen.insert(std::get<syntax::NamePattern>(name.node).name).second)
            names.push_back(&name);
    });
    return names;
}

bool Lowerer::hasNames(syntax::Pattern const& pattern)
{
    return !namesOf(pattern).empty();
}

// {{{ Parts of the tree

PatternId Lowerer::addPattern(typedtree::PatternKind kind,
                              TypeId type,
                              SourceRange range,
                              std::vector<PatternId> children)
{
    if (!_uses.type(type))
        notSupported(range, not_lowered::BuiltinTypes);
    return _tree.addPattern(
        { .kind = std::move(kind), .type = type, .range = range, .children = std::move(children) });
}

PatternId Lowerer::addPattern(typedtree::PatternKind kind,
                              syntax::Pattern const& pattern,
                              std::vector<PatternId> children)
{
    return addPattern(std::move(kind), typeOf(pattern.id), pattern.range, std::move(children));
}

PatternId Lowerer::wildcardAt(TypeId type, SourceRange range)
{
    return addPattern(typedtree::WildcardPattern {}, type, range);
}

PatternId Lowerer::bindingOf(LocalId local, SourceRange range)
{
    return addPattern(typedtree::BindPattern { .local = local, .name = {} },
                      _body.locals.at(std::to_underlying(local)).type,
                      range);
}

// }}}
// {{{ Patterns of the source

PatternId Lowerer::pattern(syntax::Pattern const& pattern, PatternNames& names)
{
    return std::visit([&](auto const& node) { return visit(pattern, node, names); }, pattern.node);
}

std::vector<PatternId> Lowerer::allPatterns(std::span<syntax::PatternPtr const> patterns, PatternNames& names)
{
    auto result = std::vector<PatternId> {};
    for (auto const& each: patterns)
        result.push_back(pattern(*each, names));
    return result;
}

std::optional<LocalId> Lowerer::localFor(syntax::Pattern const& name, PatternNames& names)
{
    auto const& text = std::get<syntax::NamePattern>(name.node).name;
    if (names.only && *names.only != text)
        return std::nullopt;
    if (auto const known = names.locals.find(text); known != names.locals.end())
        return known->second;
    auto const local = names.areCopies ? newLocal(typeOf(name.id)) : bindName(name);
    if (names.areCopies)
        names.copies.emplace_back(&name, local);
    names.locals.emplace(text, local);
    return local;
}

PatternId Lowerer::visit(syntax::Pattern const& pattern,
                         syntax::WildcardPattern const& /*node*/,
                         PatternNames& /*names*/)
{
    return wildcardAt(typeOf(pattern.id), pattern.range);
}

PatternId Lowerer::visit(syntax::Pattern const& pattern, syntax::NamePattern const& node, PatternNames& names)
{
    auto const local = localFor(pattern, names);
    return local ? addPattern(typedtree::BindPattern { .local = *local, .name = node.name }, pattern)
                 : wildcardAt(typeOf(pattern.id), pattern.range);
}

PatternId Lowerer::visit(syntax::Pattern const& pattern,
                         syntax::LiteralPattern const& node,
                         PatternNames& /*names*/)
{
    auto const add = [&](auto value) {
        return addPattern(typedtree::LiteralPattern { std::move(value) }, pattern);
    };
    auto const& literal = node.literal->node;
    if (auto const* const text = std::get_if<syntax::StringLit>(&literal))
        return add(typedtree::StringExpr { text->value });
    if (auto const* const truth = std::get_if<syntax::BoolLit>(&literal))
        return add(typedtree::BoolExpr { truth->value });
    auto const* const number = std::get_if<syntax::NumberLit>(&literal);
    if (number == nullptr)
        return add(typedtree::UnitExpr {});
    if (number->unit)
    {
        // Such a value is a record with one number in it.
        auto const amount = typedtree::IntExpr { std::format("{}", amountOf(number->text, *number->unit)) };
        auto const content =
            addPattern(typedtree::LiteralPattern { amount }, primitive(Primitive::I64), pattern.range);
        auto const quantity = syntax::UnitInfos.at(std::to_underlying(*number->unit)).quantity;
        return addPattern(typedtree::RecordPattern { { std::string { quantityInfo(quantity).field } } },
                          pattern,
                          { content });
    }
    auto const* const type = typeAs<typedtree::PrimitiveType>(typeOf(pattern.id));
    auto const kind = type == nullptr ? Primitive::I64 : type->primitive;
    if (primitiveInfo(kind).numberClass == typedtree::NumberClass::Float)
        return add(typedtree::FloatExpr { floatOf(number->text, kind) });
    return add(typedtree::IntExpr { decimalOf(number->text) });
}

PatternId Lowerer::visit(syntax::Pattern const& pattern,
                         syntax::TuplePattern const& node,
                         PatternNames& names)
{
    auto elements = allPatterns(node.elements, names);
    return addPattern(typedtree::TuplePattern {}, pattern, std::move(elements));
}

PatternId Lowerer::visit(syntax::Pattern const& pattern,
                         syntax::ConstructorPattern const& node,
                         PatternNames& names)
{
    auto const* const target = targetOf(pattern.id);
    auto const* const known = target == nullptr ? nullptr : std::get_if<CaseRef>(target);
    if (known == nullptr)
        return wildcardAt(typeOf(pattern.id), pattern.range); // It has an error.

    auto parts = std::vector<PatternId> {};
    auto const count = _declarations.partCountOf(*known);
    if (count == 1 && node.argument)
    {
        parts.push_back(this->pattern(*node.argument, names));
    }
    else if (count > 1 && node.argument)
    {
        // Several parts are written as a tuple, or as one `_`.
        if (auto const* const tuple = std::get_if<syntax::TuplePattern>(&node.argument->node))
            parts = allPatterns(tuple->elements, names);
        else if (auto const* const type = typeAs<typedtree::TupleType>(typeOf(node.argument->id)))
            for (auto const element: std::vector { type->elements })
                parts.push_back(wildcardAt(element, node.argument->range));
    }
    return addPattern(typedtree::CasePattern { known->name }, pattern, std::move(parts));
}

PatternId Lowerer::visit(syntax::Pattern const& pattern, syntax::ListPattern const& node, PatternNames& names)
{
    auto elements = allPatterns(node.elements, names);
    return addPattern(typedtree::ListPattern {}, pattern, std::move(elements));
}

PatternId Lowerer::visit(syntax::Pattern const& pattern, syntax::ConsPattern const& node, PatternNames& names)
{
    auto const head = this->pattern(*node.head, names);
    auto const tail = this->pattern(*node.tail, names);
    return addPattern(typedtree::ConsPattern {}, pattern, { head, tail });
}

PatternId Lowerer::visit(syntax::Pattern const& pattern,
                         syntax::RecordPattern const& node,
                         PatternNames& names)
{
    auto fields = std::vector<std::string> {};
    auto parts = std::vector<PatternId> {};
    for (auto const& field: node.fields)
    {
        fields.push_back(field.name);
        parts.push_back(this->pattern(*field.pattern, names));
    }
    return addPattern(typedtree::RecordPattern { std::move(fields) }, pattern, std::move(parts));
}

PatternId Lowerer::visit(syntax::Pattern const& pattern, syntax::OrPattern const& node, PatternNames& names)
{
    auto alternatives = allPatterns(node.alternatives, names);
    return addPattern(typedtree::OrPattern {}, pattern, std::move(alternatives));
}

PatternId Lowerer::visit(syntax::Pattern const& pattern, syntax::AsPattern const& node, PatternNames& names)
{
    auto const local = localFor(*node.name, names);
    auto const inner = this->pattern(*node.pattern, names);
    if (!local)
        return inner;
    return addPattern(
        typedtree::AsPattern { .local = *local, .name = std::get<syntax::NamePattern>(node.name->node).name },
        pattern,
        { inner });
}

PatternId Lowerer::visit(syntax::Pattern const& pattern,
                         syntax::ErrorPattern const& /*node*/,
                         PatternNames& /*names*/)
{
    return wildcardAt(typeOf(pattern.id), pattern.range);
}

// }}}

} // namespace endo::frontend
