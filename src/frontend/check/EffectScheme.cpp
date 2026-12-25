// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <span>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/check/EffectScheme.hpp>

namespace endo::frontend
{

namespace
{
    using typedtree::EffectSet;

    /// @return The function type that a type is, also behind a condition; null if it is none.
    [[nodiscard]] syntax::FunctionType const* functionIn(syntax::TypeExpr const& type)
    {
        auto const* const conditioned = std::get_if<syntax::ConditionedType>(&type.node);
        return conditioned != nullptr ? functionIn(*conditioned->base)
                                      : std::get_if<syntax::FunctionType>(&type.node);
    }

    /// Lists the arrows of types as written.
    class ArrowReader
    {
      public:
        /// @param arrows Receives the entries.
        explicit ArrowReader(std::vector<LatentEffects>& arrows): _arrows { arrows } {}

        /// @param type A type.
        /// @param unwritten What its outermost arrows have if there is no `uses`.
        void type(syntax::TypeExpr const& type, LatentEffects const& unwritten = {}) const
        {
            auto const* const function = functionIn(type);
            if (function == nullptr)
            {
                syntax::forEachChild(type, [&](auto const& child) {
                    // Other children are parts of a condition or a value.
                    if constexpr (std::is_same_v<std::remove_cvref_t<decltype(child)>, syntax::TypeExpr>)
                        this->type(child);
                });
                return;
            }
            auto const each = function->uses
                                  ? LatentEffects { .own = effectsIn(*function->uses),
                                                    .ofParameters = {},
                                                    .hasUnknownName = hasUnknownName(*function->uses) }
                                  : unwritten;
            for (auto const& parameter: function->parameters)
            {
                _arrows.push_back(each);
                this->type(*parameter.type);
            }
            // `a -> (b -> c)` is the same type as `a -> b -> c`.
            this->type(*function->result, function->uses ? LatentEffects {} : unwritten);
        }

      private:
        std::vector<LatentEffects>& _arrows;
    };

    /// @return Whether a parameter takes a function with any effects.
    [[nodiscard]] bool takesAnyFunction(syntax::TypeExpr const* parameter)
    {
        auto const* const function = parameter == nullptr ? nullptr : functionIn(*parameter);
        return function != nullptr && !function->uses;
    }
} // namespace

EffectSet effectsIn(syntax::EffectList const& effects)
{
    auto result = EffectSet {};
    for (auto const& written: effects.effects)
        if (auto const effect = typedtree::effectNamed(written.name))
            result = result
                     | (written.level && *effect == Effect::Shared ? EffectSet::locksFrom(*written.level)
                                                                   : EffectSet { *effect });
    return result;
}

bool hasUnknownName(syntax::EffectList const& effects)
{
    return std::ranges::any_of(
        effects.effects, [](auto const& each) { return !typedtree::effectNamed(each.name).has_value(); });
}

bool hasUnknownName(syntax::TypeExpr const& type)
{
    auto const* const function = std::get_if<syntax::FunctionType>(&type.node);
    auto found = function != nullptr && function->uses && hasUnknownName(*function->uses);
    syntax::forEachChild(type, [&](auto const& child) {
        if constexpr (std::is_same_v<std::remove_cvref_t<decltype(child)>, syntax::TypeExpr>)
            found = found || hasUnknownName(child);
    });
    return found;
}

EffectScheme effectsOfType(syntax::TypeExpr const& type)
{
    auto result =
        EffectScheme { .arrows = {}, .shown = {}, .kept = {}, .hasUnknownName = hasUnknownName(type) };
    ArrowReader { result.arrows }.type(type);
    return result;
}

EffectScheme effectsOfHead(std::span<syntax::TypeExpr const* const> parameters,
                           syntax::TypeExpr const* result,
                           std::optional<syntax::EffectList> const& uses)
{
    auto last = LatentEffects { .own = uses ? effectsIn(*uses) : EffectSet {}, .ofParameters = {} };
    for (auto const index: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(parameters.size())))
        if (takesAnyFunction(parameters[index]))
            last.ofParameters.push_back(index);

    auto scheme = EffectScheme {};
    auto const reader = ArrowReader { scheme.arrows };
    for (auto const index: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(parameters.size())))
    {
        scheme.arrows.push_back(index + 1 == parameters.size() ? last : LatentEffects {});
        if (auto const* const type = parameters[index])
            reader.type(*type, { .own = {}, .ofParameters = { index } });
    }
    if (result != nullptr)
        reader.type(*result);
    return scheme;
}

std::size_t countArrows(typedtree::TypeTable const& types, typedtree::TypeId type)
{
    auto count = std::size_t { std::holds_alternative<typedtree::FunctionType>(types[type]) ? 1U : 0U };
    for (auto const part: partsOf(types[type]))
        count += countArrows(types, part);
    return count;
}

LatentEffects effectsAtArgument(Scheme const& type, EffectScheme const& effects, uint32_t arguments)
{
    auto arrow = std::size_t { 0 };
    auto function = type.type;
    for ([[maybe_unused]] auto const passed: std::views::iota(uint32_t { 1 }, arguments))
    {
        auto const& parts = std::get<typedtree::FunctionType>(type.types[function]);
        arrow += 1 + countArrows(type.types, parts.parameter);
        function = parts.result;
    }
    return arrow < effects.arrows.size() ? effects.arrows[arrow]
                                         : LatentEffects { .own = NotKnownEffects, .ofParameters = {} };
}

} // namespace endo::frontend
