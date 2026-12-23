// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <map>
#include <optional>

#include <frontend/check/DeclaredTypes.hpp>
#include <frontend/check/Unifier.hpp>

namespace endo::frontend
{

/// Knows where a type with a condition, such as `Port`, can be used as the type that it is made of.
///
/// Its values are those of its base type, so using one as such never loses a guarantee. This also holds for
/// what contains such values, but not for a `ref`: one could write a value into it that breaks the condition.
/// The parameter of a function goes the other way.
class TypeAliases
{
  public:
    /// @param declared The declared types; must outlive this object.
    /// @param unifier Has the types; must outlive this object.
    TypeAliases(DeclaredTypes const& declared, Unifier& unifier): _declared { declared }, _unifier { unifier }
    {
    }

    /// @return Whether a type with a condition is a part of a type.
    [[nodiscard]] bool isIn(TermId type) const;

    /// @return The type that a type with a condition is made of, down to one without; other types as they
    /// are.
    [[nodiscard]] TermId plain(TermId type) const;

    /// @return A type without any type that has a condition, also in a `ref`: the one that values have when
    /// the program runs.
    [[nodiscard]] TermId erased(TermId type) { return without(type, Extent::Everywhere, _erased); }

    /// Makes a type equal to the expected one, or usable as such. After an error, a part of what is not known
    /// may have become known.
    /// @return Nothing, or why the types themselves cannot be equal.
    [[nodiscard]] std::expected<void, UnifyError> fit(TermId expected, TermId actual);

    /// Finds the type of what is one of two types.
    /// @return It, or nothing if there is none.
    [[nodiscard]] std::optional<TermId> join(TermId left, TermId right);

  private:
    /// Where types with a condition are replaced.
    enum class Extent : uint8_t
    {
        Usable,     ///< Where a value of the one type can be used as one of the other.
        Everywhere, ///< In all parts.
    };

    using Replaced = std::map<TermId, TermId>;

    [[nodiscard]] TermId baseOf(TermId type, DeclaredAlias const& alias) const;
    [[nodiscard]] DeclaredAlias const* aliasOf(TermId type) const;
    [[nodiscard]] TermId without(TermId type, Extent extent, Replaced& replaced) const;
    /// @return A type with other parts, or itself if they are the same.
    [[nodiscard]] TermId withParts(TermId type, Extent extent, Replaced const& replaced) const;
    /// @return Whether the types of a kind differ in nothing but values that can only be read.
    [[nodiscard]] bool isReadOnly(TermId type) const;
    [[nodiscard]] bool fitParts(TermId expected, TermId actual) const;

    DeclaredTypes const& _declared;
    Unifier& _unifier;
    Replaced _erased;
};

} // namespace endo::frontend
