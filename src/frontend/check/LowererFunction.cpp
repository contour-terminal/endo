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
        auto const& target = *parameter.pattern;
        auto const type = typeOf(target.id);
        auto const* const name = std::get_if<syntax::NamePattern>(&target.node);
        auto const local = name == nullptr ? newLocal(type) : bindName(target);
        result.params.push_back(
            { .local = local, .name = name == nullptr ? std::string {} : name->name, .type = type });
        // Nothing has to be taken out of `_`, `()` and the like.
        if (name != nullptr || !hasNames(target))
            continue;
        result.parts.push_back(
            { .local = local, .type = type, .pattern = pattern(target), .range = target.range });
    }
    return result;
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
                                       .notChecked = notCheckedIn(frame) },
               type,
               range,
               { result });
}

ExprId Lowerer::lambda(std::span<syntax::Parameter const> parameters,
                       syntax::Expr const& body,
                       TypeId type,
                       SourceRange range,
                       syntax::Binding const* definition,
                       syntax::TypePtr const& result)
{
    return lambda(type, range, [&] {
        leaveOut(clausesOf({
            .parameters = parameters,
            .result = result.get(),
            .definition = definition,
            .body = &body,
        }));
        auto bound = bindParameters(parameters);
        auto const exit = Exit { .target = {}, .type = resultOf(type, bound.params.size()) };
        auto const lowered = within(exit, [&] { return functionBody(bound, body); });
        return std::pair { std::move(bound.params), lowered };
    });
}

} // namespace endo::frontend
