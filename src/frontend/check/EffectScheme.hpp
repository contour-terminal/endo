// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/check/Scheme.hpp>
#include <frontend/syntax/Syntax.hpp>
#include <typedtree/Effects.hpp>

/// @file EffectScheme.hpp
/// The effects in the type of a function or value. They stand beside its Scheme, since equal types have equal
/// ids, whatever their effects are.

namespace endo::frontend
{

/// What counts for something of which nothing is known: all effects, since `process` implies the rest. An
/// effect that is lost is noticed by nobody, so no place may take "nothing" instead.
inline constexpr auto NotKnownEffects = typedtree::EffectSet {
    typedtree::Effect::Process, typedtree::Effect::State, typedtree::Effect::Gc, typedtree::Effect::Threads
} | typedtree::EffectSet::locksFrom(0);

/// What happens when one `->` of a type is passed.
struct LatentEffects
{
    typedtree::EffectSet own;           ///< Its effects.
    std::vector<uint32_t> ofParameters; ///< And those of these parameters of the function, ascending, from 0.
    /// Whether its `uses` names an effect that does not exist, which is not in `own`. In a file that the
    /// prompt runs all the same, that can be any effect: such a place takes every function, and passing the
    /// arrow counts as NotKnownEffects.
    bool hasUnknownName = false;
    bool operator==(LatentEffects const&) const = default;
};

/// The effects of a type: one entry for each `->` in it as it is written out. An arrow stands in front of
/// those in its parameter, and these in front of those in its result. An arrow
/// without an entry is not known, see NotKnownEffects.
struct EffectScheme
{
    std::vector<LatentEffects> arrows; ///< The entries.
    /// Which type variables of the definition cannot stand for a type that holds a ref, since it makes a text
    /// of their values: indices in Scheme::variables, ascending. Found from its body. Nothing if that is not
    /// known, so that all of them count.
    std::optional<std::vector<uint32_t>> shown;
    /// Which of them can stand neither for a type that holds a ref nor for a function that uses one, since a
    /// `lazy`, a `seq` or a function that it gives out keeps their values, and its type could not say so. In
    /// the same form as `shown`.
    std::optional<std::vector<uint32_t>> kept;
    /// Whether a `uses` in the type names an effect that does not exist. That one is not in the entries.
    bool hasUnknownName = false;
    bool operator==(EffectScheme const&) const = default;
};

/// @param effects Effects as written.
/// @return Those that there are. Names that are none are left out.
[[nodiscard]] typedtree::EffectSet effectsIn(syntax::EffectList const& effects);

/// @param effects Effects as written.
/// @return Whether a name in it is none.
[[nodiscard]] bool hasUnknownName(syntax::EffectList const& effects);

/// @param type A type as written.
/// @return Whether a `uses` in it names an effect that does not exist.
[[nodiscard]] bool hasUnknownName(syntax::TypeExpr const& type);

/// Reads the effects of a type that is not the head of a definition. An arrow without `uses` has none.
/// @param type The type as written.
/// @return One entry for each arrow. A type that is only named has none, whatever it is made of.
[[nodiscard]] EffectScheme effectsOfType(syntax::TypeExpr const& type);

/// Reads the effects of a function from its head alone.
///
/// They stand at the arrow of the last parameter, since fewer arguments run nothing. A parameter whose type
/// is a function type without `uses` takes any function, and the effects of that one are added there.
/// @param parameters The types of the parameters; null for one without a written type, such as `()`.
/// @param result The type of the result; null if none is written.
/// @param uses The effects of the function; none if not written.
/// @return One entry for each arrow of the type of the function.
[[nodiscard]] EffectScheme effectsOfHead(std::span<syntax::TypeExpr const* const> parameters,
                                         syntax::TypeExpr const* result,
                                         std::optional<syntax::EffectList> const& uses);

/// @param types Has the type.
/// @param type A type.
/// @return The number of arrows in it as it is written out, and so of the entries in its EffectScheme.
[[nodiscard]] std::size_t countArrows(typedtree::TypeTable const& types, typedtree::TypeId type);

/// @param type The type of a function.
/// @param effects Its effects.
/// @param arguments The number of arguments of a call: at least 1, and at most as many as the type takes.
/// @return What passing the last of them does.
[[nodiscard]] LatentEffects effectsAtArgument(Scheme const& type,
                                              EffectScheme const& effects,
                                              uint32_t arguments);

/// @param scheme The type of a function or value.
/// @param effects Its effects.
/// @param parameterNames The names of the parameters of a function, an empty one for `()`; empty if they are
///                       not to be written.
/// @return Both as in Natives.endoi: `(path: str) -> result<i64, str> uses fs.read`. Behind it the limits, as
///         toString(Scheme const&) writes them.
[[nodiscard]] std::string toString(Scheme const& scheme,
                                   EffectScheme const& effects,
                                   std::span<std::string const> parameterNames = {});

/// Writes what stands behind the `val` for a function or value of a module, as in Natives.endoi:
/// `largest<'a: ordered> : (xs: list<'a>) -> option<'a>`. A variable that is in EffectScheme::shown has the
/// limit `refFree`, unless another limit implies that. With two limits it is `'a: (functionFree, refFree)`.
/// One that is in EffectScheme::kept has the limit `crosses`, which implies `refFree`.
/// @param name The name.
/// @param scheme Its type.
/// @param effects Its effects.
/// @param parameterNames The names of the parameters of a function, an empty one for `()` or a pattern. Empty
///                       for a value: if that holds a function, its effects count at each arrow, and not at
///                       the last one only.
/// @return The text.
[[nodiscard]] std::string declarationOf(std::string_view name,
                                        Scheme const& scheme,
                                        EffectScheme const& effects,
                                        std::span<std::string const> parameterNames);

} // namespace endo::frontend
