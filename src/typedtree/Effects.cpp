// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <optional>
#include <string>
#include <string_view>

#include <typedtree/Effects.hpp>

namespace endo::typedtree
{

namespace
{
    constexpr auto AllEffects = [] {
        auto all = EffectSet {};
        for (auto const& info: EffectInfos)
            all = all | EffectSet { info.effect };
        return all;
    }();
} // namespace

std::optional<Effect> effectNamed(std::string_view name) noexcept
{
    auto const* const info = std::ranges::find(EffectInfos, name, &EffectInfo::name);
    return info == EffectInfos.end() ? std::nullopt : std::optional { info->effect };
}

EffectSet withImplied(EffectSet effects) noexcept
{
    return effects.contains(Effect::Process) ? AllEffects : effects;
}

EffectSet shortest(EffectSet effects) noexcept
{
    return effects.contains(Effect::Process) ? EffectSet { Effect::Process } : effects;
}

std::string toString(EffectSet effects)
{
    if (effects.empty())
        return "none";
    auto text = std::string {};
    for (auto const& info: EffectInfos)
        if (effects.contains(info.effect))
        {
            text += text.empty() ? "" : ", ";
            text += info.name;
        }
    return text;
}

} // namespace endo::typedtree
