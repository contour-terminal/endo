// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <expected>
#include <optional>
#include <span>
#include <vector>

#include <typedtree/Tree.hpp>
#include <verifier/Questions.hpp>
#include <verifier/Solver.hpp>

/// @file Proofs.hpp
/// Asks a solver about all places of a tree.
namespace endo::verifier
{

/// What came out for a question.
struct Proof
{
    QuestionKind kind {};                        ///< See Question::kind.
    std::optional<typedtree::MarkId> mark;       ///< See Question::mark.
    std::optional<typedtree::SourceRange> place; ///< See Question::place.
    Verdict verdict;
};

/// @param tree A valid tree.
/// @param modules The modules that it imports, see questionsAbout().
/// @return What came out for each question, in their order; or why the solver could not be asked.
[[nodiscard]] std::expected<std::vector<Proof>, SolverError> prove(typedtree::Tree const& tree,
                                                                   Modules const& modules,
                                                                   Solver& solver);

/// @return Whether a proof is about something that is wrong, or could be.
[[nodiscard]] bool isMistake(Proof const& proof);

/// @param tree The tree.
/// @param proofs What prove() has said about it.
/// @return The table for the code generator, with the marks of which all questions are proven. A `requires`
/// that
///         other files or later lines can break keeps its check.
[[nodiscard]] typedtree::ProofTable tableOf(typedtree::Tree const& tree, std::span<Proof const> proofs);

/// @param tree A tree of the library, for which the build of endo has proven everything.
/// @return The same table without a look at the proofs.
[[nodiscard]] typedtree::ProofTable tableOfProven(typedtree::Tree const& tree);

} // namespace endo::verifier
