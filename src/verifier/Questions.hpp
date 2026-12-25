// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include <typedtree/Tree.hpp>
#include <verifier/Terms.hpp>

/// @file Questions.hpp
/// Turns the places of a typed tree that need a proof into questions.
namespace endo::verifier
{

/// What a proof of a question means.
enum class QuestionKind : std::uint8_t
{
    Check,         ///< The check of the mark cannot fail.
    Contradiction, ///< Each `requires` up to the mark can never hold together, so whatever is proven behind
                   ///< them says nothing. Nobody wants that proof.
};

/// Whether the check of a mark can fail.
struct Question
{
    QuestionKind kind {};
    std::optional<typedtree::MarkId> mark; ///< Nothing for a `requires` of a function in another file.
    TermId path {}; ///< What is known when the program gets there. If it is false, it never does.
    /// What has to hold. Nothing if the verifier does not understand the place; then it stays open.
    std::optional<TermId> claim;
    /// Where the program gets there, if that is not the place of the mark: for a `requires`, the use of the
    /// function.
    std::optional<typedtree::SourceRange> place;
};

/// Something that repeats and does not say why it ends. The verifier guesses a number that could get smaller
/// each time: a parameter, the distance between two, or that in the condition of a loop.
struct Repetition
{
    /// A function that calls itself, or one of a group that call each other.
    struct Function
    {
        std::string name;
        typedtree::SourceRange body; ///< Where its body is.
    };

    std::vector<Function> functions;            ///< The functions; empty for a loop.
    std::optional<typedtree::SourceRange> loop; ///< Where the loop is.
    std::vector<std::vector<Question>> guesses; ///< It ends if all questions of one guess are proven.
    /// Whether it can repeat in a way that no question is about, so that no guess helps.
    bool isOpen = false;
};

/// The questions about a tree.
struct Questions
{
    Terms terms;
    /// In the order of the marks, behind those without one. A mark can have several: an `invariant` has to
    /// hold in front of the loop and behind each round, and a `requires` at each use of the function. If
    /// nothing uses it, that has none.
    std::vector<Question> questions;
    std::vector<Repetition> repetitions; ///< What has no `decreases`.
};

/// The trees of the modules that a program imports, by the name in an ImportRef. If one is not here, or null,
/// nobody knows what its functions need, so nothing that uses them is proven.
using Modules = std::map<std::string, typedtree::Tree const*, std::less<>>;

/// Follows the code of all functions, lambdas and the top level, in the order in which it is evaluated.
///
/// What it does not understand is an unknown value, so that a claim about it cannot be proven. A place whose
/// check stays in the program is known to have passed once the program goes on behind it, but not in a
/// `finally`, which also runs after a check that failed.
///
/// A function is looked at once, knowing only its `requires`. Who calls it knows only its `ensures`.
/// @param tree A valid tree.
/// @param modules The modules that it imports. Only their conditions are looked at.
/// @return All marks are proven if all of these are.
[[nodiscard]] Questions questionsAbout(typedtree::Tree const& tree, Modules const& modules = {});

} // namespace endo::verifier
