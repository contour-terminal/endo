// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <typedtree/Tree.hpp>
#include <typedtree/Validator.hpp>

/// @file ValidatorFacts.hpp
/// What all parts of the validator share: the errors found so far, and answers about types and names.
/// Not part of the interface of the library.

namespace endo::typedtree::validation
{

/// A type written in terms of the generics of a declaration, with the types that stand for them.
struct Instance
{
    TypeId type {}; ///< The type as declared.
    std::optional<std::span<TypeId const>>
        arguments; ///< The types for its variables; empty to take it as it is.
};

/// What a use of a function or value needs to know about it.
struct Definition
{
    TypeId type {};                      ///< Its type; curried for a function.
    uint32_t arity {};                   ///< The number of parameters; 0 for a value.
    std::span<Generic const> generics;   ///< Its generics.
    std::span<MarkKind const> callMarks; ///< The marks that a call of it carries.
};

/// A curried function type, taken apart.
struct Signature
{
    std::vector<TypeId> parameters; ///< The types of the first parameters.
    TypeId result {};               ///< The type that remains.
};

/// A union case or record, as seen through a type with arguments.
struct FieldsOf
{
    std::vector<Field> fields;                        ///< The fields as declared.
    std::optional<std::span<TypeId const>> arguments; ///< The types for the variables in them.
};

/// The module of all built-in types.
constexpr auto BuiltinModule = std::string_view { "builtin" };

/// Whether values of a built-in record can be compared with `<`, which is not so for other records.
enum class RecordOrder : uint8_t
{
    None,
    Ordered,
};

/// Where values of a built-in record can come from.
enum class RecordSource : uint8_t
{
    Anywhere,     ///< Also from a `record` or `updateRecord` in the tree.
    OnlyBuiltins, ///< Only from built-in functions, because its fields depend on each other.
};

/// A field of a built-in record.
struct BuiltinField
{
    std::string_view name; ///< Its name.
    Primitive type {};     ///< Its type.
};

/// A record type of the module `builtin` whose meaning goes beyond its fields.
struct BuiltinRecord
{
    std::string_view name;                        ///< The name of the type.
    std::span<BuiltinField const> fields;         ///< Its fields in the order of declaration.
    RecordOrder order = RecordOrder::None;        ///< Whether it is ordered.
    RecordSource source = RecordSource::Anywhere; ///< Where its values come from.
};

/// @param module The module of a type.
/// @param name The name of the type.
/// @return The built-in record with that name, or null if the type is none of them.
[[nodiscard]] BuiltinRecord const* findBuiltinRecord(std::string_view module, std::string_view name);

/// Counts something in words.
/// @return For example `1 child` or `2 children`.
[[nodiscard]] std::string counted(std::size_t count, std::string_view one, std::string_view many);

/// Collects the errors of a tree, whose ids must all be valid, and answers questions about its types and
/// names.
class Facts
{
  public:
    /// @param tree The tree to answer questions about. Must outlive this object.
    explicit Facts(Tree const& tree);

    /// @return The tree.
    [[nodiscard]] Tree const& tree() const noexcept { return _tree; }

    /// Adds an error.
    /// @param where The expression it is at; empty for a declaration.
    /// @param message What is wrong.
    void report(std::optional<ExprId> where, std::string message);

    /// @return All errors reported so far, which are removed.
    [[nodiscard]] std::vector<ValidationError> takeErrors() noexcept { return std::move(_errors); }

    /// @return A type in words, cut off if it is very long.
    [[nodiscard]] std::string describe(TypeId id) const;
    /// @return The name of a function or value.
    [[nodiscard]] std::string describe(Target const& target) const;

    /// @return The number of generics a type needs: one more than the highest number of a variable in it.
    [[nodiscard]] uint64_t genericsNeeded(TypeId id) const;

    /// Checks once for each type that all named types in it are declared and have the right number of
    /// arguments.
    /// @param id The type.
    /// @param where The expression that mentions it, if any.
    void checkNames(TypeId id, std::optional<ExprId> where);

    /// Checks a type that a declaration mentions: its names, and that its variables are declared.
    /// @param id The type.
    /// @param name What mentions it, for the message.
    /// @param parameters The number of type parameters there.
    void checkDeclaredType(TypeId id, std::string_view name, std::size_t parameters);

    /// @param id A type.
    /// @param constraint A restriction.
    /// @param generics The generics that the type's variables stand for.
    /// @return Whether the type meets the restriction.
    [[nodiscard]] bool meets(TypeId id, Constraint constraint, std::span<Generic const> generics) const;

    /// Reports a type that does not meet a restriction.
    void requireConstraint(TypeId id, Constraint constraint, std::span<Generic const> generics, ExprId where);

    /// @return Whether a type is what the instance becomes when its variables are replaced.
    [[nodiscard]] bool isSame(Instance const& expected, TypeId actual) const;

    /// @return The kind of number a type is; None for other types.
    [[nodiscard]] NumberClass numberClass(TypeId id) const;

    /// @return The primitive type with this id, or empty.
    [[nodiscard]] std::optional<Primitive> primitive(TypeId id) const;

    /// @param id A type of the tree.
    /// @return The parts of the type if it is of the kind asked for, otherwise null.
    template <typename Kind>
    [[nodiscard]] Kind const* as(TypeId id) const
    {
        return std::get_if<Kind>(&_tree.types()[id]);
    }

    /// @return The declaration of a named type; null for other types and unknown names.
    [[nodiscard]] TypeDecl const* declarationOf(TypeId id) const;

    /// @return Whether a type is the built-in record `Error`.
    [[nodiscard]] bool isBuiltinError(TypeId id) const;

    /// Takes the first parameters off a curried function type.
    /// @param type The function type.
    /// @param count The number of parameters.
    /// @return The parts, or empty if the type does not take so many.
    [[nodiscard]] std::optional<Signature> signatureOf(TypeId type, std::size_t count) const;

    /// Like signatureOf(), but reports a type that does not take so many parameters.
    /// @param name What has the type, for the message.
    std::optional<Signature> requireSignature(TypeId type,
                                              std::size_t count,
                                              std::string_view name,
                                              std::optional<ExprId> where);

    /// Finds a function or value, and reports one that does not exist or is not listed under `uses`.
    [[nodiscard]] std::optional<Definition> resolve(Target const& target, std::optional<ExprId> where);

    /// @return The fields of a record type, or empty if the type is no record.
    [[nodiscard]] std::optional<FieldsOf> recordFields(TypeId id) const;

    /// @return The fields of a case of a union, option or result type, or empty if it has no such case.
    [[nodiscard]] std::optional<FieldsOf> caseFields(TypeId id, std::string_view name) const;

    /// Finds the type of a field of a record, or of one that every case of a union has.
    /// @return Its type, or empty if there is no such field.
    [[nodiscard]] std::optional<Instance> fieldType(TypeId id, std::string_view name) const;

    /// Reports names that are not fields of a record, or occur twice.
    /// @return The type of each name; empty where the name is wrong.
    [[nodiscard]] std::vector<std::optional<Instance>> fieldTypes(TypeId record,
                                                                  std::span<std::string const> names,
                                                                  ExprId where);

    /// Reports a closing function that is not the one the type declares.
    /// @param type The type of the value to close.
    /// @param close The function that is to close it.
    void checkCloses(TypeId type, Target const& close, std::optional<ExprId> where);

    /// Reports a literal whose type does not have such a value.
    /// @param literal The literal.
    /// @param type Its type.
    /// @param name What has the type, for the message.
    void checkLiteral(IntExpr const& literal,
                      TypeId type,
                      std::string_view name,
                      std::optional<ExprId> where);
    /// @copydoc checkLiteral
    void checkLiteral(FloatExpr const& literal,
                      TypeId type,
                      std::string_view name,
                      std::optional<ExprId> where);

    /// Reports a type that is not the expected one.
    /// @param name What has the type, for the message.
    void expectType(TypeId actual,
                    Instance const& expected,
                    std::string_view name,
                    std::optional<ExprId> where);

    /// Reports a type that is not a certain primitive.
    /// @copydetails expectType
    void expectType(TypeId actual, Primitive expected, std::string_view name, std::optional<ExprId> where);

    /// Reports a type of the wrong kind.
    /// @param expected The kind in words, such as `a list`.
    void reportKind(TypeId actual,
                    std::string_view expected,
                    std::string_view name,
                    std::optional<ExprId> where);

  private:
    /// Finds the types that contain something, directly or through named types.
    /// @param isSource Tells for a type whether it is what is looked for.
    /// @return For each type whether it contains it.
    template <typename Predicate>
    [[nodiscard]] std::vector<bool> typesContaining(Predicate isSource) const;

    Tree const& _tree;
    std::vector<ValidationError> _errors;
    std::vector<uint64_t> _genericsNeeded; ///< By type.
    std::vector<bool> _hasFunction;        ///< By type.
    std::vector<bool> _isIncomparable;     ///< By type.
    std::vector<bool> _namesChecked;       ///< By type.
};

} // namespace endo::typedtree::validation
