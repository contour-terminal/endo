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
    Float32, ///< An `f32`, with infinities and not-a-number as in IEEE 754.
    Float64, ///< An `f64`, in the same way.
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
    Theory, ///< A function or value that a solver knows, as SMT-LIB writes it.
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
    std::string
        text; ///< The digits of a Number, the name of a Symbol, or the function of an Apply or Theory.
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

    [[nodiscard]] TermId add(TermId one, TermId other);
    [[nodiscard]] TermId subtract(TermId one, TermId other);
    [[nodiscard]] TermId multiply(TermId one, TermId other);
    /// @return The quotient as Endo computes it: rounded to zero. The divisor is not 0.
    [[nodiscard]] TermId quotient(TermId dividend, TermId divisor);
    /// @return The remainder as Endo computes it: with the sign of the first one. The divisor is not 0.
    [[nodiscard]] TermId remainder(TermId one, TermId other);
    [[nodiscard]] TermId less(TermId one, TermId other);
    [[nodiscard]] TermId atMost(TermId one, TermId other);
    [[nodiscard]] TermId equal(TermId one, TermId other);
    [[nodiscard]] TermId negation(TermId value);
    [[nodiscard]] TermId both(TermId one, TermId other);
    [[nodiscard]] TermId either(TermId one, TermId other);
    [[nodiscard]] TermId choose(TermId condition, TermId then, TermId otherwise);
    /// @param function Its name. One name always has the same sorts.
    [[nodiscard]] TermId apply(std::string function, Sort sort, std::vector<TermId> arguments);

    /// @param sort Float32 or Float64.
    /// @param value A value that the sort holds exactly.
    [[nodiscard]] TermId floating(Sort sort, double value);

    /// @param function A function of floats in SMT-LIB, such as `fp.lt` or `fp.add RNE`.
    [[nodiscard]] TermId theory(std::string function, Sort sort, std::vector<TermId> arguments);

    /// @param term A term.
    /// @param parts As many as it has.
    /// @return The same operation on other parts.
    [[nodiscard]] TermId withParts(TermId term, std::vector<TermId> parts);

    /// Says something that is always true about a term, such as the limits of its type. It belongs to each
    /// question that has the term.
    /// @param term A Symbol or an Apply.
    void always(TermId term, TermId fact);

    /// @return How many terms there are. The next new one has this number.
    [[nodiscard]] std::size_t size() const noexcept { return _terms.size(); }

    [[nodiscard]] Term const& operator[](TermId id) const { return _terms[static_cast<std::size_t>(id)]; }

    /// @return What always() said about a term.
    [[nodiscard]] std::span<TermId const> factsAbout(TermId term) const;

    /// Gives a term the name that the program has for it.
    /// @param term A Symbol or an Apply.
    void call(TermId term, std::string_view name) { _names.insert_or_assign(term, name); }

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
