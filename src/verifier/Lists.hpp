// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <verifier/Terms.hpp>

/// @file Lists.hpp
/// What the verifier knows about lists and about conditions on all of their elements.
///
/// "All elements of this list fulfil that condition" is a truth value of which a solver knows nothing by
/// itself. Lists says about it what follows from its meaning, but only for the lists, tails and elements that
/// a program mentions. So no question has a quantifier, and what is not said stays unproven.
namespace endo::verifier
{

/// A condition on one value, see Lists::condition().
enum class ConditionId : std::uint32_t
{
};

/// Makes the terms of lists. Whatever it says holds for every list, also in a part of the program that is
/// never reached.
class Lists
{
  public:
    /// @param terms Where the terms are; must outlive this object.
    explicit Lists(Terms& terms) noexcept: _terms { terms } {}

    [[nodiscard]] TermId length(TermId list);

    /// @return All elements but the first one. Of an empty list, nothing is known about it.
    [[nodiscard]] TermId tail(TermId list);

    /// @param sort The sort of the element.
    /// @return An element. Behind the end, nothing is known about it.
    [[nodiscard]] TermId element(TermId list, TermId index, Sort sort);

    // What a list is made of. It holds only if `isPossible` does: a number that does
    // not fit its type is never an element.

    void noteLiteral(TermId list, std::vector<TermId> elements, TermId isPossible);
    void noteCons(TermId list, TermId head, TermId rest, TermId isPossible);
    void noteAppend(TermId list, TermId first, TermId second);

    /// Finds out what a condition says.
    /// @param sort The sort of the values that it is about.
    /// @param evaluate Computes it for a value of which nothing is known.
    /// @return The condition: the same one if it says the same with the same values from around it. Nothing
    /// if it
    ///         depends on something that is not known: that could be different for each element.
    [[nodiscard]] std::optional<ConditionId> condition(Sort sort,
                                                       std::function<TermId(TermId)> const& evaluate);

    /// @return Whether all elements of a list fulfil a condition.
    [[nodiscard]] TermId all(ConditionId condition, TermId list);

  private:
    struct Condition
    {
        TermId body {};  ///< What it says about `value`.
        TermId value {}; ///< Stands for the value; only bodies have it. The innermost condition counts.
        std::size_t height = 0; ///< More than that of each condition in the body.
    };

    struct Literal
    {
        std::vector<TermId> elements;
        TermId isPossible {};
    };

    struct Cons
    {
        TermId head {};
        TermId rest {};
        TermId isPossible {};
    };

    struct Append
    {
        TermId first {};
        TermId second {};
    };

    /// Whether what is made now takes part in what is said about lists.
    enum class Linking : std::uint8_t
    {
        No, ///< It is a part of the body of a condition, which no question has.
        Yes,
    };

    /// Replaces a value in a term, also in the bodies of the conditions in it.
    class Replacement;

    [[nodiscard]] Condition const& operator[](ConditionId id) const
    {
        return _conditions[static_cast<std::size_t>(id)];
    }

    /// @return What a condition says about a value; nothing if that has another sort, or if this goes too
    /// deep.
    [[nodiscard]] std::optional<TermId> holdsFor(ConditionId condition, TermId value);

    [[nodiscard]] ConditionId add(TermId body, TermId value);

    /// Calls something for each condition in a term, without those in their bodies.
    void visitConditions(TermId term, std::function<void(ConditionId)> const& visit) const;

    /// @return Whether a term has an unknown value from `first` on, also in the body of a condition.
    [[nodiscard]] bool hasUnknownFrom(TermId term, std::size_t first) const;

    /// @return The truth value itself, of which nothing has been said yet.
    [[nodiscard]] TermId plainAll(ConditionId condition, TermId list);

    void linkParts(ConditionId condition, TermId list, TermId truth);
    void linkElement(ConditionId condition, TermId list, TermId index, TermId element);
    void linkTail(ConditionId condition, TermId list, TermId tail);

    /// How deep conditions are looked into, one because of another. Two that name elements of each other's
    /// lists would never end.
    static constexpr auto MaxDepth = 3;

    Terms& _terms;
    Linking _linking = Linking::Yes;
    int _depth = 0;
    std::vector<Condition> _conditions;
    std::map<std::pair<TermId, TermId>, ConditionId> _ids; ///< By the body and the value in it.
    /// What stands for the values, by sort and height.
    std::map<std::pair<Sort, std::size_t>, TermId> _values;
    /// What each truth value that all() has made is about.
    std::map<TermId, std::pair<ConditionId, TermId>> _meanings;
    std::map<std::pair<ConditionId, TermId>, TermId> _truths; ///< The linked ones by their meaning.
    std::map<TermId, std::variant<Literal, Cons, Append>> _shapes;
    std::map<TermId, std::set<ConditionId>> _asked;                  ///< Those of which all() was asked.
    std::map<TermId, std::set<std::pair<TermId, TermId>>> _elements; ///< Those mentioned, with their indices.
    std::map<TermId, TermId> _tails;                                 ///< Those mentioned.
};

} // namespace endo::verifier
