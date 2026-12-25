// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include <frontend/catalogue/OwnedKinds.hpp>
#include <frontend/catalogue/ResultSources.hpp>
#include <frontend/syntax/Syntax.hpp>
#include <typedtree/Tree.hpp>

/// Who has to finish a value, such as an open file.
///
/// A value has one owner: a name, or what is around the expression that gives it. A `let use` finishes its
/// value at the end of its block, an arm the new values that its pattern names, unless its body gives them
/// on, and a `for` the elements of a new list. What belongs to something else is only lent to them. Whoever
/// is not sure whose a value is never finishes it, but there is a warning. This is found out once on the
/// source, also for a generic function: a value whose type is a variable belongs to whoever gave it.
namespace endo::frontend
{

struct RuleInput;
class Reports;

/// A value that an arm finishes at its end.
struct FinishedValue
{
    OwnedKind const* kind {}; ///< Never null; belongs to the catalogue.
    /// The names of the source for it; never empty. Alternatives can give it different ones besides the
    /// first.
    std::vector<typedtree::LocalId> names;
};

/// What happens at the end of an arm.
struct ArmEnd
{
    std::vector<FinishedValue> finishes;  ///< In the order in which the pattern names them.
    std::set<typedtree::LocalId> givenOn; ///< The names of new values that the body gives on instead.
};

/// The names that finish their value at their end without a word, see findLendingMistakes().
struct OwnerEnds
{
    /// Whether a name still has its value at its end.
    enum class Holds : uint8_t
    {
        Always,
        Maybe, ///< It can be handed over before, so the program has to know.
    };

    /// By the pattern of the name: a `let`, or a parameter with `own`.
    std::unordered_map<syntax::NodeId, Holds> names;
    /// The parameters with `mut`. Their value goes back to the caller, but another one can take its place
    /// before that.
    std::unordered_map<syntax::NodeId, Holds> lent;
    /// The expressions that hand over what such a name has, with its pattern.
    std::unordered_map<syntax::NodeId, syntax::NodeId> handedOver;
    /// The assignments that put another value into such a name, with its pattern. The old value ends there.
    std::unordered_map<syntax::NodeId, syntax::NodeId> replaced;
};

/// Who finishes the values that have to be finished.
struct Ownership
{
    /// By the pattern of the arm; only arms with something to say.
    std::unordered_map<syntax::NodeId, ArmEnd> arms;

    /// What a `for` over new values finishes at the end of each round, by its pattern.
    std::unordered_map<syntax::NodeId, std::vector<FinishedValue>> loops;

    /// Whose the values are that each function gives, also a local one, and each half of a property; by its
    /// pattern, see ResolvedBinding::node. For other files, see ModuleValue::sources.
    std::unordered_map<syntax::NodeId, ResultSources> functions;

    OwnerEnds ends; ///< What ends without a word.

    /// @param pattern The pattern of an arm.
    /// @return What happens at its end; null if there is nothing to say.
    [[nodiscard]] ArmEnd const* findArm(syntax::NodeId pattern) const
    {
        auto const known = arms.find(pattern);
        return known == arms.end() ? nullptr : &known->second;
    }
};

/// Finds it out, and reports what is wrong or suspicious.
/// @param input The file, which can have errors: what has no type is left out.
/// @param reports Receives an error for a value that is given out and finished, and a warning for one that
///                nothing finishes.
[[nodiscard]] Ownership findOwnership(RuleInput const& input, Reports& reports);

} // namespace endo::frontend
