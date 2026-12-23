// SPDX-License-Identifier: Apache-2.0
#include <cstddef>
#include <format>
#include <map>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/check/Inferrer.hpp>
#include <frontend/syntax/LostNames.hpp>

/// Patterns, except those for records.
namespace endo::frontend
{

void Inferrer::bind(syntax::Pattern const& pattern, TermId type, Mutability mutability)
{
    _result.typeOf[std::to_underlying(pattern.id)] = type;
    // What only names a value keeps its type; to look into it, its base type is needed.
    auto const isWhole = std::holds_alternative<syntax::NamePattern>(pattern.node)
                         || std::holds_alternative<syntax::AsPattern>(pattern.node)
                         || std::holds_alternative<syntax::OrPattern>(pattern.node);
    auto const known = isWhole ? type : _aliases.plain(type);
    std::visit([&](auto const& node) { visit(pattern, node, known, mutability); }, pattern.node);
}

void Inferrer::visit(syntax::Pattern const& /*pattern*/,
                     syntax::WildcardPattern const& /*node*/,
                     TermId /*type*/,
                     Mutability /*mutability*/)
{
}

void Inferrer::visit(syntax::Pattern const& pattern,
                     syntax::NamePattern const& /*node*/,
                     TermId type,
                     Mutability mutability)
{
    define(pattern.id,
           { .scheme = { .type = type, .variables = {} },
             .mutability = mutability,
             .fixedArguments = {},
             .open = {} });
}

void Inferrer::visit(syntax::Pattern const& /*pattern*/,
                     syntax::LiteralPattern const& node,
                     TermId type,
                     Mutability /*mutability*/)
{
    check(*node.literal, type);
}

void Inferrer::visit(syntax::Pattern const& pattern,
                     syntax::TuplePattern const& node,
                     TermId type,
                     Mutability mutability)
{
    auto parts = std::vector<TermId> {};
    for ([[maybe_unused]] auto const& element: node.elements)
        parts.push_back(fresh());
    fitPattern(pattern, type, _unifier.make(TermKind::Tuple, parts));
    for (auto const& [element, part]: std::views::zip(node.elements, parts))
        bind(*element, part, mutability);
}

void Inferrer::visit(syntax::Pattern const& /*pattern*/,
                     syntax::ErrorPattern const& /*node*/,
                     TermId type,
                     Mutability /*mutability*/)
{
    _unifier.giveUp(type);
}

void Inferrer::fitPattern(syntax::Pattern const& pattern, TermId type, TermId needed)
{
    auto const result = _unifier.unify(type, needed);
    if (result)
        return;
    _errors.mismatch(pattern.range, type, needed, result.error());
    _unifier.giveUp(needed);
}

void Inferrer::visit(syntax::Pattern const& pattern,
                     syntax::ListPattern const& node,
                     TermId type,
                     Mutability mutability)
{
    auto const element = fresh();
    fitPattern(pattern, type, _unifier.make(TermKind::List, { element }));
    for (auto const& each: node.elements)
        bind(*each, element, mutability);
}

void Inferrer::visit(syntax::Pattern const& pattern,
                     syntax::ConsPattern const& node,
                     TermId type,
                     Mutability mutability)
{
    auto const element = fresh();
    auto const list = _unifier.make(TermKind::List, { element });
    fitPattern(pattern, type, list);
    bind(*node.head, element, mutability);
    bind(*node.tail, list, mutability);
}

void Inferrer::visit(syntax::Pattern const& pattern,
                     syntax::ConstructorPattern const& node,
                     TermId type,
                     Mutability mutability)
{
    auto const* const target = targetOf(pattern.id);
    auto const* const ref = target == nullptr ? nullptr : std::get_if<CaseRef>(target);
    auto const* const scheme = ref == nullptr ? nullptr : caseScheme(*ref);
    if (scheme == nullptr)
    {
        _unifier.giveUp(type);
        if (node.argument)
            bind(*node.argument, _unifier.any(), mutability);
        return;
    }
    auto const instance = _unifier.instantiate(*scheme, _level).type;
    auto const holdsValue = _unifier.kind(instance) == TermKind::Function;
    fitPattern(pattern, type, holdsValue ? _unifier.part(instance, 1) : instance);

    auto const* const own = _declared.findUnion({ .module = ref->type.module, .name = ref->type.name });
    auto const count =
        own == nullptr ? std::size_t { holdsValue ? 1U : 0U } : own->find(ref->name)->parts.size();
    auto const isRight = checkCaseParts(pattern, node, count);
    if (node.argument)
        bind(*node.argument, isRight ? _unifier.part(instance, 0) : _unifier.any(), mutability);
}

bool Inferrer::checkCaseParts(syntax::Pattern const& pattern,
                              syntax::ConstructorPattern const& node,
                              std::size_t count)
{
    if (count <= 1)
    {
        if ((node.argument != nullptr) == (count == 1))
            return true;
        _errors.report(pattern.range,
                       std::format("the case '{}' holds {} value", node.name, count == 0 ? "no" : "a"),
                       std::format("write {}{}", node.name, count == 0 ? "" : " _"));
        return false;
    }
    // The parts are no value of their own, so they cannot have one name.
    if (node.argument)
    {
        if (std::holds_alternative<syntax::WildcardPattern>(node.argument->node)
            || std::holds_alternative<syntax::ErrorPattern>(node.argument->node))
            return true;
        auto const* const parts = std::get_if<syntax::TuplePattern>(&node.argument->node);
        if (parts != nullptr && parts->elements.size() == count)
            return true;
    }
    constexpr auto Letters = std::string_view { "abcdefgh" };
    auto names = std::string {};
    for (auto const index: std::views::iota(std::size_t { 0 }, count))
        names += std::format("{}{}", index == 0 ? "" : ", ", index < Letters.size() ? Letters[index] : '_');
    _errors.report(pattern.range,
                   std::format("the case '{}' holds {} values", node.name, count),
                   std::format("write {} ({})", node.name, names));
    return false;
}

void Inferrer::visit(syntax::Pattern const& /*pattern*/,
                     syntax::OrPattern const& node,
                     TermId type,
                     Mutability mutability)
{
    for (auto const& alternative: node.alternatives)
        bind(*alternative, type, mutability);
    joinAlternatives(node, mutability);
}

void Inferrer::joinAlternatives(syntax::OrPattern const& node, Mutability mutability)
{
    auto types = std::map<std::string_view, TermId> {};
    auto const visitNames = [&](auto const& visitName) {
        for (auto const& alternative: node.alternatives)
            syntax::forEachName(*alternative, [&](syntax::Pattern const& name) {
                visitName(name, std::string_view { std::get<syntax::NamePattern>(name.node).name });
            });
    };
    visitNames([&](syntax::Pattern const& pattern, std::string_view name) {
        auto const type = *_result.typeOf[std::to_underlying(pattern.id)];
        auto const [known, isNew] = types.emplace(name, type);
        if (isNew)
            return;
        if (auto const both = _aliases.join(known->second, type))
        {
            known->second = *both;
            return;
        }
        auto write = TermWriter { _unifier };
        _errors.report(pattern.range,
                       std::format("'{}' has different types in the alternatives: {} and {}",
                                   name,
                                   write(known->second),
                                   write(type)),
                       "write a case of its own for each");
        known->second = _unifier.any();
    });
    visitNames(
        [&](syntax::Pattern const& name, std::string_view text) { bind(name, types.at(text), mutability); });
}

void Inferrer::visit(syntax::Pattern const& /*pattern*/,
                     syntax::AsPattern const& node,
                     TermId type,
                     Mutability mutability)
{
    bind(*node.pattern, type, mutability);
    bind(*node.name, type, mutability);
}

} // namespace endo::frontend
