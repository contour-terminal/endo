// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <compare>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

/// @file Types.hpp
/// The interned types of a typed tree. docs/internals/typed-tree.md describes them.

namespace endo::typedtree
{

/// Identifies a type within its TypeTable. Two types are equal exactly if their ids are.
enum class TypeId : uint32_t
{
};

/// The types without parts.
enum class Primitive : uint8_t
{
    I8,
    I16,
    I32,
    I64,
    U8,
    U16,
    U32,
    U64,
    F32,
    F64,
    BigInt,
    Bool,
    Str,
    Unit,
};

/// What kind of number a primitive type holds. The values are single bits, so that a table can name several.
enum class NumberClass : uint8_t
{
    None = 0b0'0001,     ///< Not a number.
    Signed = 0b0'0010,   ///< A signed integer of a fixed size.
    Unsigned = 0b0'0100, ///< An unsigned integer of a fixed size.
    BigInt = 0b0'1000,   ///< The unlimited integer.
    Float = 0b1'0000,    ///< A floating point number.
};

/// Describes one primitive type.
struct PrimitiveInfo
{
    Primitive primitive {};                        ///< The type described.
    std::string_view name;                         ///< Its name in the text form.
    NumberClass numberClass { NumberClass::None }; ///< The kind of number it holds.
    uint8_t bits {};                               ///< The size of a fixed-size number, otherwise 0.
};

/// Looks up the description of a primitive type.
/// @param primitive The type to look up.
/// @return Its description.
[[nodiscard]] PrimitiveInfo const& primitiveInfo(Primitive primitive) noexcept;

/// A type without parts.
struct PrimitiveType
{
    Primitive primitive {}; ///< Which one.
    auto operator<=>(PrimitiveType const&) const = default;
};

/// The n-th generic of the function, value or type declaration the type stands in.
struct TypeVariable
{
    uint32_t index {}; ///< Counted from 0.
    auto operator<=>(TypeVariable const&) const = default;
};

/// What a function does with the value that a parameter gets.
enum class Passing : uint8_t
{
    Look,   ///< `x: T`: it is lent for the time of the call, and only looked at.
    Change, ///< `x: mut T`: it is lent, and can be changed.
    Take,   ///< `x: own T`: it is handed over for good.
};

/// A function of one parameter. Functions of several parameters are curried.
struct FunctionType
{
    TypeId parameter {}; ///< The type of the parameter.
    TypeId result {};    ///< The type of the result, which may be a function again.
    /// Only for the front end, which checks it. In a tree it is always Look.
    Passing passing {};
    auto operator<=>(FunctionType const&) const = default;
};

/// A list.
struct ListType
{
    TypeId element {}; ///< The type of the elements.
    auto operator<=>(ListType const&) const = default;
};

/// An optional value.
struct OptionType
{
    TypeId value {}; ///< The type of the content of `Some`.
    auto operator<=>(OptionType const&) const = default;
};

/// A value or an error.
struct ResultType
{
    TypeId ok {};    ///< The type of the content of `Ok`.
    TypeId error {}; ///< The type of the content of `Error`.
    auto operator<=>(ResultType const&) const = default;
};

/// A tuple of two or more elements.
struct TupleType
{
    std::vector<TypeId> elements; ///< The types of the elements.
    auto operator<=>(TupleType const&) const = default;
};

/// A mutable reference.
struct RefType
{
    TypeId value {}; ///< The type of the content.
    auto operator<=>(RefType const&) const = default;
};

/// A value that is computed when first forced.
struct LazyType
{
    TypeId value {}; ///< The type of the computed value.
    auto operator<=>(LazyType const&) const = default;
};

/// A sequence whose elements are computed when asked for.
struct SeqType
{
    TypeId element {}; ///< The type of the elements.
    auto operator<=>(SeqType const&) const = default;
};

/// A record, union or opaque type, identified by module and name.
struct NamedType
{
    std::string module;            ///< The declaring module, `builtin`, or empty for a script or session.
    std::string name;              ///< The name of the type.
    std::vector<TypeId> arguments; ///< One type for each parameter of the declaration.
    auto operator<=>(NamedType const&) const = default;
};

/// Any type. The parts of a type are ids in the same TypeTable.
using Type = std::variant<PrimitiveType,
                          TypeVariable,
                          FunctionType,
                          ListType,
                          OptionType,
                          ResultType,
                          TupleType,
                          RefType,
                          LazyType,
                          SeqType,
                          NamedType>;

/// Lists the types a type is directly made of.
/// @param type The type to take apart.
/// @return The ids of its parts, in the order of the text form.
[[nodiscard]] std::vector<TypeId> partsOf(Type const& type);

/// Owns the types of a tree and gives equal types equal ids.
class TypeTable
{
  public:
    /// Adds a type unless an equal one is there already.
    /// @param type The type to add. Its parts must have been interned before.
    /// @return The id of the type; the same structure always gives the same id.
    TypeId intern(Type type);

    /// @param id An id for which contains() is true.
    /// @return The type with that id.
    [[nodiscard]] Type const& operator[](TypeId id) const;

    /// @param id The id to look for.
    /// @return Whether the table has a type with that id.
    [[nodiscard]] bool contains(TypeId id) const noexcept;

    /// @return The number of types; their ids are the numbers below it.
    [[nodiscard]] std::size_t size() const noexcept;

  private:
    std::vector<Type> _types;
    std::map<Type, TypeId> _ids;
};

} // namespace endo::typedtree
