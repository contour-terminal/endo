// SPDX-License-Identifier: Apache-2.0
#include <utility>
#include <variant>

#include <frontend/check/CommandPlaces.hpp>
#include <frontend/check/EffectWalk.hpp>

/// Commands, properties, and what ends a block. All of them count as `process`, which implies every other
/// effect but `state`: that is coarse, but never loses one.
namespace endo::frontend
{

namespace
{
    using typedtree::Effect;
    using typedtree::EffectSet;

    /// What a program does.
    constexpr auto OfPrograms = EffectSet { Effect::Process };

    /// What the code of a property can do.
    constexpr auto Anything = EffectSet { Effect::Process, Effect::State };
} // namespace

void EffectWalk::walkArgument(syntax::CommandArgument const& argument)
{
    for (auto const& part: argument.parts)
        walkIfAny(part.value);
    walkIfAny(argument.value);
}

EffectWalk::Value EffectWalk::visit(syntax::Expr const& expr, syntax::CommandExpr const& node)
{
    countEffects(OfPrograms, CauseKind::Command, {}, expr.range);
    for (auto const& variable: node.env)
        walkIfAny(variable.value);
    auto last = PlainShape;
    for (auto const& stage: node.stages)
    {
        last = PlainShape;
        if (auto const* const function = std::get_if<syntax::FunctionStage>(&stage))
        {
            last =
                pass(walk(*function->function), { PlainShape, function->range }, *function->function).shape;
            continue;
        }
        auto const& program = std::get<syntax::ProgramStage>(stage);
        // Such as `source`, which changes the session.
        if (auto const* const builtin = builtinCommandOf(program))
            countEffects(builtin->effects, CauseKind::Command, std::string { builtin->name }, program.range);
        walkArgument(program.program);
        for (auto const& argument: program.arguments)
            walkArgument(argument);
        for (auto const& redirect: program.redirects)
            if (redirect.target)
                walkArgument(*redirect.target);
    }
    return { .shape = _shapes.make(ShapeKind::Result, { last, PlainShape }) };
}

EffectWalk::Value EffectWalk::readProperty(std::string name,
                                           std::optional<typedtree::TypeId> type,
                                           SourceRange range)
{
    countEffects(Anything, CauseKind::Property, std::move(name), range);
    auto const shape = _shapes.fresh(type);
    _shapes.forEachArrow(shape, ArrowPosition::Given, [&](EffectNode node, ArrowPosition /*position*/) {
        _graph.add(node, Anything);
    });
    return { .shape = shape };
}

void EffectWalk::writeProperty(std::string name, ShapeId value, SourceRange range)
{
    countEffects(Anything, CauseKind::Property, name, range);
    // Whoever reads the property can call what is in it.
    _shapes.forEachArrow(value, ArrowPosition::Given, [&](EffectNode node, ArrowPosition position) {
        if (position != ArrowPosition::Taken)
            count(node, CauseKind::Property, name, range);
    });
}

void EffectWalk::finishLater(syntax::Pattern const& pattern)
{
    countEffects(OfPrograms, CauseKind::Finishes, {}, pattern.range);
}

void EffectWalk::exportVariable(syntax::Pattern const& pattern)
{
    countEffects(OfPrograms, CauseKind::Export, {}, pattern.range);
}

} // namespace endo::frontend
