// SPDX-License-Identifier: Apache-2.0
#include <utility>
#include <variant>

#include <frontend/check/EffectWalk.hpp>

/// Refs, and variables at the top level.
namespace endo::frontend
{

void EffectWalk::useRef(syntax::Expr const& ref)
{
    // Every ref counts as one that others can change, which never loses an effect.
    countEffects({ typedtree::Effect::State }, CauseKind::Ref, nameOf(ref), ref.range);
}

void EffectWalk::useVariable(std::string name, SourceRange range)
{
    countEffects({ typedtree::Effect::State }, CauseKind::Variable, std::move(name), range);
}

bool EffectWalk::isVariable(Target const& target) const
{
    auto const* const topLevel = std::get_if<TopLevelRef>(&target);
    return topLevel != nullptr && _isVariable[std::to_underlying(topLevel->binding)];
}

} // namespace endo::frontend
