// SPDX-License-Identifier: Apache-2.0
#include <ranges>

#include <frontend/check/Lowerer.hpp>

/// Functions and patterns.
namespace endo::frontend
{

std::optional<uint32_t> Lowerer::fixedArgumentsOf(std::span<syntax::Parameter const> parameters)
{
    if (parameters.empty() || parameters.back().kind != syntax::ParameterKind::Variadic)
        return std::nullopt;
    return static_cast<uint32_t>(parameters.size() - 1);
}

Lowerer::Parameters Lowerer::bindParameters(std::span<syntax::Parameter const> parameters)
{
    auto result = Parameters {};
    for (auto const& parameter: parameters)
    {
        leaveOutCondition(parameter.type);
        auto const& target = *parameter.pattern;
        auto const type = typeOf(target.id);
        auto const* const name = std::get_if<syntax::NamePattern>(&target.node);
        auto const local = name == nullptr ? newLocal(type) : bindName(target);
        result.params.push_back(
            { .local = local, .name = name == nullptr ? std::string {} : name->name, .type = type });
        // Nothing has to be taken out of `_` and `()`.
        if (name != nullptr || !hasNames(target))
            continue;
        result.parts.push_back(
            { .local = local, .type = type, .pattern = pattern(target), .range = target.range });
    }
    return result;
}

bool Lowerer::hasNames(syntax::Pattern const& pattern)
{
    // Another kind of pattern has to be looked at, so that it is reported.
    if (std::holds_alternative<syntax::WildcardPattern>(pattern.node) || isUnit(pattern))
        return false;
    auto const* const tuple = std::get_if<syntax::TuplePattern>(&pattern.node);
    return tuple == nullptr
           || std::ranges::any_of(tuple->elements, [](auto const& element) { return hasNames(*element); });
}

bool Lowerer::isUnit(syntax::Pattern const& pattern)
{
    auto const* const literal = std::get_if<syntax::LiteralPattern>(&pattern.node);
    return literal != nullptr && std::holds_alternative<syntax::UnitLit>(literal->literal->node);
}

ExprId Lowerer::functionBody(Parameters const& parameters, syntax::Expr const& body)
{
    auto result = lower(body, Position::Tail);
    for (auto const& part: parameters.parts | std::views::reverse)
        result = takeApart(localAt(part.local, part.range), part.pattern, result, body.range);
    return result;
}

ExprId Lowerer::takeApart(ExprId value, PatternId pattern, ExprId body, SourceRange range)
{
    auto const type = _tree.expr(body).type;
    return add(typedtree::MatchExpr { { { .pattern = pattern, .guard = {}, .body = body } } },
               type,
               range,
               { value });
}

ExprId Lowerer::lambda(TypeId type,
                       SourceRange range,
                       std::function<std::pair<std::vector<typedtree::Param>, ExprId>()> const& body)
{
    _body.frames.emplace_back();
    auto [params, result] = body();
    auto const frame = std::move(_body.frames.back());
    _body.frames.pop_back();
    return add(typedtree::LambdaExpr { .params = std::move(params),
                                       .captures = { frame.captures.begin(), frame.captures.end() },
                                       .notChecked = clausesOf(frame) },
               type,
               range,
               { result });
}

ExprId Lowerer::lambda(std::span<syntax::Parameter const> parameters,
                       syntax::Expr const& body,
                       TypeId type,
                       SourceRange range,
                       syntax::Clauses const* clauses,
                       syntax::TypePtr const& result)
{
    return lambda(type, range, [&] {
        if (clauses != nullptr)
            leaveOut(*clauses);
        leaveOutCondition(result);
        auto bound = bindParameters(parameters);
        auto const lowered = functionBody(bound, body);
        return std::pair { std::move(bound.params), lowered };
    });
}

PatternId Lowerer::pattern(syntax::Pattern const& pattern, PatternNames& names)
{
    return std::visit([&](auto const& node) { return visit(pattern, node, names); }, pattern.node);
}

PatternId Lowerer::addPattern(typedtree::PatternKind kind,
                              syntax::Pattern const& pattern,
                              std::vector<PatternId> children)
{
    auto const type = typeOf(pattern.id);
    if (!_uses.type(type))
        notSupported(pattern.range, not_lowered::BuiltinTypes);
    return _tree.addPattern(
        { .kind = std::move(kind), .type = type, .range = pattern.range, .children = std::move(children) });
}

PatternId Lowerer::visit(syntax::Pattern const& pattern,
                         syntax::WildcardPattern const& /*node*/,
                         PatternNames& /*names*/)
{
    return addPattern(typedtree::WildcardPattern {}, pattern);
}

PatternId Lowerer::visit(syntax::Pattern const& pattern, syntax::NamePattern const& node, PatternNames& names)
{
    if (names.only && *names.only != pattern.id)
        return addPattern(typedtree::WildcardPattern {}, pattern);
    auto const local = names.areCopies ? newLocal(typeOf(pattern.id)) : bindName(pattern);
    if (names.areCopies)
        names.copies.emplace_back(&pattern, local);
    return addPattern(typedtree::BindPattern { .local = local, .name = node.name }, pattern);
}

PatternId Lowerer::visit(syntax::Pattern const& pattern,
                         syntax::LiteralPattern const& node,
                         PatternNames& /*names*/)
{
    if (!isUnit(pattern))
        notSupported(pattern.range, NotLoweredName<std::remove_cvref_t<decltype(node)>>);
    return addPattern(typedtree::LiteralPattern { typedtree::UnitExpr {} }, pattern);
}

PatternId Lowerer::visit(syntax::Pattern const& pattern,
                         syntax::TuplePattern const& node,
                         PatternNames& names)
{
    auto elements = std::vector<PatternId> {};
    for (auto const& element: node.elements)
        elements.push_back(this->pattern(*element, names));
    return addPattern(typedtree::TuplePattern {}, pattern, std::move(elements));
}

PatternId Lowerer::visit(syntax::Pattern const& pattern,
                         syntax::ErrorPattern const& /*node*/,
                         PatternNames& /*names*/)
{
    return addPattern(typedtree::WildcardPattern {}, pattern);
}

} // namespace endo::frontend
