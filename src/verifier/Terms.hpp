// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <compare>
#include <cstddef>
#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

/// @file Terms.hpp
/// What the verifier asks about: values that a program computes, as formulas. Nothing here knows a solver.
namespace endo::verifier
{

/// What a term stands for.
enum class Sort : std::uint8_t
{
    Integer, ///< A whole number without limits.
    Truth,   ///< `true` or `false`.
    Value,   ///< Anything else. Only what functions such as `length` say about it is known.
};

/// How a term is made of others.
enum class Operation : std::uint8_t
{
    Symbol,   ///< An unknown value.
    Number,   ///< A literal.
    True,     ///< The truth value.
    Add,      ///< Of two numbers.
    Subtract, ///< Of two numbers.
    Multiply, ///< Of two numbers.
    Divide, ///< Rounds to negative infinity, or up if the divisor is negative, as in SMT-LIB. The divisor is
            ///< not 0.
    Less,   ///< Of two numbers.
    AtMost, ///< Of two numbers.
    Equal,  ///< Of two terms of one sort.
    Not,    ///< Of a truth value.
    And,    ///< Of two truth values.
    Or,     ///< Of two truth values.
    Choose, ///< The second one if the first one is true, or else the third.
    Apply,  ///< A function of which nothing is known but that equal arguments give equal results.
};

/// Identifies a term within its Terms. The parts of a term have smaller numbers than it has.
enum class TermId : std::uint32_t
{
};

/// A term.
struct Term
{
    Operation operation {};
    Sort sort {};
    std::string text; ///< The digits of a Number, the name of a Symbol, or the function of an Apply.
    std::vector<TermId> parts;
    auto operator<=>(Term const&) const = default;
};

/// Owns terms. The same term is there once, so that two are the same exactly if their ids are.
class Terms
{
  public:
    /// @param name What the program calls it; empty if it has no name.
    /// @return A new unknown value, different from all others.
    [[nodiscard]] TermId unknown(Sort sort, std::string_view name = {});

    [[nodiscard]] TermId number(std::string digits);
    [[nodiscard]] TermId number(std::int64_t value);
    [[nodiscard]] TermId truth(bool value);

    // Each of these simplifies what is known already, so that questions stay short.

    [[nodiscard]] TermId add(TermId left, TermId right);
    [[nodiscard]] TermId subtract(TermId left, TermId right);
    [[nodiscard]] TermId multiply(TermId left, TermId right);
    /// @return The quotient as Endo computes it: rounded to zero. The divisor is not 0.
    [[nodiscard]] TermId quotient(TermId left, TermId right);
    /// @return The remainder as Endo computes it: with the sign of the left one. The divisor is not 0.
    [[nodiscard]] TermId remainder(TermId left, TermId right);
    [[nodiscard]] TermId less(TermId left, TermId right);
    [[nodiscard]] TermId atMost(TermId left, TermId right);
    [[nodiscard]] TermId equal(TermId left, TermId right);
    [[nodiscard]] TermId negation(TermId value);
    [[nodiscard]] TermId both(TermId left, TermId right);
    [[nodiscard]] TermId either(TermId left, TermId right);
    [[nodiscard]] TermId choose(TermId condition, TermId then, TermId otherwise);
    /// @param function Its name. One name always has the same sorts.
    [[nodiscard]] TermId apply(std::string function, Sort sort, std::vector<TermId> arguments);

    /// Says something that is always true about a term, such as the limits of its type. It belongs to each
    /// question that has the term.
    /// @param term A Symbol or an Apply.
    void always(TermId term, TermId fact);

    [[nodiscard]] Term const& operator[](TermId id) const { return _terms[static_cast<std::size_t>(id)]; }

    /// @return What always() said about a term.
    [[nodiscard]] std::span<TermId const> factsAbout(TermId term) const;

    /// @param term A Symbol.
    /// @return What the program calls it; empty if it has no name there.
    [[nodiscard]] std::string_view nameOf(TermId term) const;

    [[nodiscard]] bool isTrue(TermId term) const { return (*this)[term].operation == Operation::True; }

    [[nodiscard]] bool isFalse(TermId term) const;

  private:
    [[nodiscard]] TermId make(Term term);

    std::vector<Term> _terms;
    std::map<Term, TermId> _ids;
    std::map<TermId, std::vector<TermId>> _facts;
    std::map<TermId, std::string> _names;
};

/// @param roots Terms.
/// @return They, all of their parts, and all facts about these with their parts; ascending, so that each
/// stands
///         behind its parts.
[[nodiscard]] std::vector<TermId> neededFor(Terms const& terms, std::span<TermId const> roots);

} // namespace endo::verifier
