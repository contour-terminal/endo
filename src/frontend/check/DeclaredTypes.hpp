// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <frontend/check/Unifier.hpp>
#include <frontend/syntax/Syntax.hpp>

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
    Reached, ///< One of a module that only other modules import. A value can have it, but not name it.
};

/// The type parameters of a type: nothing for a type variable, and the type of its values for a value
/// parameter such as `'n: bigint`.
using TypeParameters = std::vector<std::optional<TermId>>;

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

/// A case of a union.
struct DeclaredCase
{
    std::string name;                 ///< Its name.
    std::vector<DeclaredField> parts; ///< What it holds; the names can be empty.
    /// The type of the case as a function or value. Several parts are taken as one tuple.
    InferredScheme make;
};

/// A union type.
struct DeclaredUnion
{
    TypeName name;                   ///< Its name.
    std::vector<DeclaredCase> cases; ///< Its cases in the order of their declaration.

    /// @param caseName A name.
    /// @return The case with it, or null if there is none.
    [[nodiscard]] DeclaredCase const* find(std::string_view caseName) const;
};

/// A type whose values are those of another type for which a condition holds.
struct DeclaredAlias
{
    TypeName name;       ///< Its name.
    InferredScheme base; ///< The other type, as that of a function that takes a value and returns it as such.
    InferredScheme make; ///< The type of the function `Port`.
    InferredScheme tryToMake; ///< The type of the function `tryPort`.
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
    /// @param shown The types of earlier commands that are in scope; must outlive this object. Null if none
    /// is
    ///              hidden.
    explicit DeclaredTypes(std::set<TypeName> const* shown = nullptr): _shown { shown } {}

    /// Notes the file of a module, for textOf().
    void addFile(std::string const& module, std::string file) { _files.emplace(module, std::move(file)); }

    /// @return The name of a type for a message. If another type is written the same, that of a module has
    /// its
    ///         file behind it, and an older one of an earlier command is called `P (defined earlier)`.
    [[nodiscard]] std::string textOf(TypeName const& name) const;

    /// Adds the name of a type, so that others can mention it. A second call replaces the parameters.
    /// @param parameters Its type parameters.
    void addName(TypeName const& name, TypeParameters parameters);

    /// @return The type parameters of a type; null if it is not known.
    [[nodiscard]] TypeParameters const* parametersOf(TypeName const& name) const;

    /// Adds a record. A later one with the same name is ignored; that has been reported.
    void add(DeclaredRecord record);

    /// Adds a union. A later type with the same name is ignored; that has been reported.
    void add(DeclaredUnion type);

    /// Adds a type with a condition. A later type with the same name is ignored; that has been reported.
    void add(DeclaredAlias type);

    /// @return The union with a name, or null if there is none.
    [[nodiscard]] DeclaredUnion const* findUnion(TypeName const& name) const;

    /// @return The type with a condition that has a name, or null if there is none.
    [[nodiscard]] DeclaredAlias const* findAlias(TypeName const& name) const;

    /// @return All records, by their names.
    [[nodiscard]] auto const& records() const noexcept { return _records; }

    /// @return All unions, by their names.
    [[nodiscard]] auto const& unions() const noexcept { return _unions; }

    /// @return All types with a condition, by their names.
    [[nodiscard]] auto const& aliases() const noexcept { return _aliases; }

    /// @return Whether there is any type with a condition.
    [[nodiscard]] bool hasAliases() const noexcept { return !_aliases.empty(); }

    /// @return The record with a name, or null if there is none.
    [[nodiscard]] DeclaredRecord const* findRecord(TypeName const& name) const;

    /// @param fields The names of fields, at least one.
    /// @return The records of an origin that have them, in the order in which they were added. Those of
    ///         earlier commands that are not in scope any more are left out.
    [[nodiscard]] std::vector<DeclaredRecord const*> findRecords(std::span<std::string_view const> fields,
                                                                 FieldMatch match,
                                                                 TypeOrigin origin) const;

    /// Finds out which types can be compared and which ones hold no function. Call it once, when all types
    /// of the program are there.
    /// @param unifier Has their types.
    void findLimits(Unifier& unifier);

    /// @param unifier Has their types.
    /// @return The types that have themselves inside with arguments that grow, such as `N<list<'a>>` in
    /// `N<'a>`, also
    ///         through other types. What describes such a type to a running program has no end.
    [[nodiscard]] std::set<TypeName> findGrowing(Unifier& unifier) const;

    /// @param type A type of the program.
    /// @param limit Comparable, Ordered or FunctionFree.
    /// @return Whether it meets the limit, apart from its type arguments; see NamedTypeRule.
    [[nodiscard]] bool meets(TypeName const& type, TypeLimit limit) const;

  private:
    void findLimit(Unifier& unifier, TypeLimit limit);
    void findOrdered(Unifier& unifier);
    [[nodiscard]] bool isHidden(TypeName const& name) const;

    std::set<TypeName> const* _shown;
    std::map<TypeName, TypeParameters> _parameters;
    std::map<std::string, std::string> _files; ///< By the name of the module.
    std::map<TypeName, DeclaredUnion> _unions;
    std::map<TypeName, DeclaredAlias> _aliases;
    /// What each type holds, each as the type of a function that takes a value of the type and returns it.
    std::map<TypeName, std::vector<InferredScheme>> _contents;
    std::set<TypeName> _ordered; ///< The types with a condition whose values can be compared with `<`.
    std::map<TypeName, DeclaredRecord> _records;
    /// By the name of a field, the records that have it.
    std::map<std::string, std::vector<DeclaredRecord const*>, std::less<>> _byField;
    std::map<TypeName, LimitSet> _notMet; ///< The limits that a type does not meet.
};

} // namespace endo::frontend
