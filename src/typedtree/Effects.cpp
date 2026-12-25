// SPDX-License-Identifier: Apache-2.0
#include <format>
#include <optional>
#include <string>
#include <string_view>

#include <typedtree/Effects.hpp>

namespace endo::typedtree
{

namespace
{
    /// @return What some effects imply; not these themselves, unless another one implies them.
    [[nodiscard]] EffectSet impliedBy(EffectSet effects) noexcept
    {
        auto implied = EffectSet {};
        for (auto const& info: EffectInfos)
            if (effects.contains(info.effect))
                implied = implied | info.implies;
        return implied;
    }
} // namespace

std::optional<Effect> effectNamed(std::string_view name) noexcept
{
    for (auto const& info: EffectInfos)
        if (info.name == name)
            return info.effect;
    return std::nullopt;
}

EffectSet withImplied(EffectSet effects) noexcept
{
    return effects | impliedBy(effects);
}

EffectSet shortest(EffectSet effects) noexcept
{
    return effects - impliedBy(effects);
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
            if (auto const lowest = effects.lowestLock(); lowest && info.effect == Effect::Shared)
                text += std::format(" {}", *lowest);
        }
    return text;
}

} // namespace endo::typedtree
