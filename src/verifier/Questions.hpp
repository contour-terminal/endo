// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <optional>
#include <vector>

#include <typedtree/Tree.hpp>
#include <verifier/Terms.hpp>

/// @file Questions.hpp
/// Turns the places of a typed tree that need a proof into questions.
namespace endo::verifier
{

/// Whether the check of a mark can fail.
struct Question
{
    typedtree::MarkId mark {};
    TermId path {}; ///< What is known when the program gets there. If it is false, it never does.
    /// What has to hold. Nothing if the verifier does not understand the place; then it stays open.
    std::optional<TermId> claim;
};

/// The questions about a tree.
struct Questions
{
    Terms terms;
    std::vector<Question> questions; ///< One for each mark, in the order of the marks.
};

/// Follows the code of all functions, lambdas and the top level, in the order in which it is evaluated.
///
/// What it does not understand is an unknown value, so that a claim about it cannot be proven. A place whose
/// check stays in the program is known to have passed once the program goes on behind it, but not in a
/// `finally`, which also runs after a check that failed.
/// @param tree A valid tree.
/// @return A question for each mark.
[[nodiscard]] Questions questionsAbout(typedtree::Tree const& tree);

} // namespace endo::verifier
