// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <functional>
#include <map>
#include <string>
#include <variant>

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

/// @param binding A definition.
/// @return The function that it consists of, `let f = fun …`; null if it has parameters or is something else.
[[nodiscard]] inline syntax::Lambda const* wholeLambdaOf(syntax::Binding const& binding)
{
    return binding.parameters.empty() ? std::get_if<syntax::Lambda>(&binding.body->node) : nullptr;
}

} // namespace endo::frontend
