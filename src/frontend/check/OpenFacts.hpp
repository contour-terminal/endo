// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <functional>
#include <map>
#include <string>
#include <string_view>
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
};

/// What is known about a file.
struct OpenFactsOfFile
{
    std::map<std::string, OpenFacts, std::less<>> names; ///< By the names in ResolvedFile::bindings.
    Answer importWaits {}; ///< Whether it waits for a proof that the code at the top level ends.
};

/// @param file A file.
/// @param imported The modules that it imports. What one of them does not know, and one that is missing,
/// counts
///                 as Yes.
/// @return The facts about all names at its top level, also of private ones.
[[nodiscard]] OpenFactsOfFile openFactsOf(TypedFile const& file, ModuleExports const& imported);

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
