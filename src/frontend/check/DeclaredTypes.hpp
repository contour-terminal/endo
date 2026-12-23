// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <frontend/check/Unifier.hpp>

/// What the types with a name are made of, while the types in a file are inferred.
namespace endo::frontend
{

/// A field of a record.
struct DeclaredField
{
    std::string name; ///< Its name.
    /// Its type, as that of a function that takes the record and returns the field. So each use of a generic
    /// record is an instance of the whole.
    InferredScheme type;
};

/// Whether a type is written in a program or a part of Endo.
enum class TypeOrigin : uint8_t
{
    BuiltIn, ///< A type of the catalogue.
    Program, ///< One that the file declares or imports.
};

/// A record type.
struct DeclaredRecord
{
    TypeName name;                     ///< Its name.
    TypeOrigin origin {};              ///< Where it comes from.
    std::size_t parameters = 0;        ///< The number of its type parameters.
    std::vector<DeclaredField> fields; ///< Its fields in the order of their declaration.

    /// @param field A name.
    /// @return The field with it, or null if there is none.
    [[nodiscard]] DeclaredField const* find(std::string_view field) const;
};

/// Which records findRecords() looks for.
enum class FieldMatch : uint8_t
{
    Some, ///< Those with at least the fields that are given.
    All,  ///< Those with exactly these fields.
};

/// Knows the types that have a name, first by their names and then by what they are made of.
class DeclaredTypes
{
  public:
    /// Adds the name of a type, so that others can mention it.
    /// @param parameters The number of its type parameters.
    void addName(TypeName const& name, std::size_t parameters);

    /// @return The number of type parameters of a type; none if it is not known.
    [[nodiscard]] std::optional<std::size_t> parametersOf(TypeName const& name) const;

    /// Adds a record. A later one with the same name is ignored; that has been reported.
    void add(DeclaredRecord record);

    /// @return The record with a name, or null if there is none.
    [[nodiscard]] DeclaredRecord const* findRecord(TypeName const& name) const;

    /// @param fields The names of fields, at least one.
    /// @return The records of an origin that have them, in the order in which they were added.
    [[nodiscard]] std::vector<DeclaredRecord const*> findRecords(std::span<std::string_view const> fields,
                                                                 FieldMatch match,
                                                                 TypeOrigin origin) const;

    /// Finds out which types can be compared and which ones hold no function. Call it once, when all types
    /// of the program are there.
    /// @param unifier Has their types.
    void findLimits(Unifier& unifier);

    /// @param type A type of the program.
    /// @param limit Comparable, Ordered or FunctionFree.
    /// @return Whether it meets the limit, apart from its type arguments; see NamedTypeRule.
    [[nodiscard]] bool meets(TypeName const& type, TypeLimit limit) const;

  private:
    void findLimit(Unifier& unifier, TypeLimit limit);

    std::map<TypeName, std::size_t> _parameters;
    std::map<TypeName, DeclaredRecord> _records;
    /// By the name of a field, the records that have it.
    std::map<std::string, std::vector<DeclaredRecord const*>, std::less<>> _byField;
    std::map<TypeName, LimitSet> _notMet; ///< The limits that a type does not meet.
};

} // namespace endo::frontend
