// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <expected>
#include <vector>

#include <typedtree/Tree.hpp>
#include <verifier/Solver.hpp>

/// @file Proofs.hpp
/// Asks a solver about all places of a tree.
namespace endo::verifier
{

/// What came out for a mark.
struct Proof
{
    typedtree::MarkId mark {};
    Verdict verdict;
};

/// @param tree A valid tree.
/// @return What came out for each mark, in their order; or why the solver could not be asked.
[[nodiscard]] std::expected<std::vector<Proof>, SolverError> prove(typedtree::Tree const& tree,
                                                                   Solver& solver);

/// @return The table for the code generator, with the marks that are proven.
[[nodiscard]] typedtree::ProofTable tableOf(std::vector<Proof> const& proofs);

} // namespace endo::verifier
