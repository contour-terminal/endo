// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>
#include <variant>
#include <vector>

#include <frontend/check/Inference.hpp>
#include <frontend/check/Modules.hpp>
#include <frontend/syntax/Syntax.hpp>

/// @file OpenFacts.hpp
/// What the types and effects of the names of a file do not say about them.

namespace endo::frontend
{

/// What a type does not say about a name. If something is not certain, the answer is Yes.
struct OpenFacts
{
    Answer conditions {};    ///< See ModuleValue::conditions.
    Answer isOfOthers {};    ///< Whether some of these conditions belong to a function that it gives out.
    Answer waitsForProof {}; ///< See ModuleValue::waitsForProof.
    typedtree::EffectSet undeclared; ///< See ModuleValue::undeclared.
    Answer furtherEffects {};        ///< See ModuleValue::furtherEffects.
};

/// What is known about a file.
struct OpenFactsOfFile
{
    /// By ResolvedBinding::node. In a script, a later definition can have the same name.
    std::unordered_map<syntax::NodeId, OpenFacts> definitions;
    /// By the names in ResolvedFile::bindings, of the last definition of each.
    std::map<std::string, OpenFacts, std::less<>> names;
    Answer importWaits {};   ///< Whether it waits for a proof that the code at the top level ends.
    Answer importFurther {}; ///< The same as ModuleValue::furtherEffects for the code at the top level.
};

/// @param file A file.
/// @param imported The modules that it imports. What one of them does not know, and one that is missing,
/// counts
///                 as Yes.
/// @return The facts about all names at its top level, also of private ones.
[[nodiscard]] OpenFactsOfFile openFactsOf(TypedFile const& file, ModuleExports const& imported);

/// @param body What some code does.
/// @param shown The effects that its signature shows.
/// @return What the code does besides, if what it calls does what that declares, and with a loop of its own
///         that `process` does not cover.
[[nodiscard]] typedtree::EffectSet undeclaredIn(BodyEffects const& body, typedtree::EffectSet shown);

/// @return Whether the code does even more than that, since something that it calls does not declare all.
[[nodiscard]] bool reachesUndeclared(BodyEffects const& body, typedtree::EffectSet shown);

/// @param file A file.
/// @param definition A definition in it.
/// @return Whether somewhere in it a function is given where its effects are not allowed, or its head names
/// an
///         effect that does not exist.
[[nodiscard]] bool hasWrongEffects(TypedFile const& file, syntax::Binding const& definition);

/// @return Whether a value can hold a function of which its type says no more, as in a record.
[[nodiscard]] bool canHoldFunction(typedtree::TypeTable const& types, typedtree::TypeId type);

/// @param file A file with its effects.
/// @param half The `get` or `set` of a property at its top level.
/// @param function The definition of that.
/// @return The effects that count for who uses it: those that it declares, or else those that it has, if it
///         need not declare them.
[[nodiscard]] typedtree::EffectSet effectsOfHalf(TypedFile const& file,
                                                 ResolvedBinding const& half,
                                                 syntax::Binding const& function);

/// Finds the facts about a function inside of another definition. Nobody follows its calls, so what is said
/// is that it has none of what the code around it has none of.
/// @param facts Those of the file.
/// @param local The function.
/// @param around The definition at the top level around it; null in the code that runs at the import.
/// @return The facts, NotKnown where the code around it leaves that open.
[[nodiscard]] OpenFacts openFactsOfLocal(TypedFile const& file,
                                         ModuleExports const& imported,
                                         OpenFactsOfFile const& facts,
                                         syntax::Binding const& local,
                                         syntax::Binding const* around);

/// Says that a name has more conditions than those that are shown.
inline constexpr auto HiddenConditions = std::string_view { "has conditions that are not shown here" };

/// Says that Ending::WaitsForProof holds for something that a name does.
inline constexpr auto EndingWaits = std::string_view { "whether it ends waits for a proof" };

/// @param binding A definition.
/// @return The function that it consists of, `let f = fun …`; null if it has parameters or is something else.
[[nodiscard]] inline syntax::Lambda const* wholeLambdaOf(syntax::Binding const& binding)
{
    return binding.parameters.empty() ? std::get_if<syntax::Lambda>(&binding.body->node) : nullptr;
}

/// @return The name of a parameter; empty for `()` or a pattern.
[[nodiscard]] std::string nameOf(syntax::Parameter const& parameter);

/// @param binding A definition.
/// @return The names of its parameters, see nameOf(); none for a value, and for a `fun` with a type in front:
///         then that one counts, and it has no names. In this form declarationOf() takes them.
[[nodiscard]] std::vector<std::string> parameterNamesOf(syntax::Binding const& binding);

} // namespace endo::frontend
