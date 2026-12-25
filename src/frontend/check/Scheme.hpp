// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <typedtree/Types.hpp>

namespace endo::frontend
{

/// What a type variable is limited to; Integer and Number only occur in the catalogue.
enum class TypeLimit : uint8_t
{
    Comparable,   ///< Its values can be compared with `==`.
    Ordered,      ///< Its values can be compared with `<`.
    FunctionFree, ///< It contains no function.
    Integer,      ///< It is an integer type of a fixed size.
    Number,       ///< It is any number type.
};

/// The number of values of TypeLimit.
inline constexpr auto TypeLimitCount = std::size_t { 5 };

/// @param limit A limit.
/// @return Its name, as it is written in Natives.endoi and in messages.
[[nodiscard]] std::string_view toString(TypeLimit limit) noexcept;

/// The name of a type that a file or the catalogue declares.
struct TypeName
{
    std::string module; ///< As in typedtree::NamedType.
    std::string name;   ///< The name in there.
    auto operator<=>(TypeName const&) const = default;
};

/// @return The name of a type as messages write it: with its module, if that is another one.
[[nodiscard]] std::string toString(TypeName const& name);

/// @return What a type in a signature has in front of a parameter: `own ` or `mut `; empty for Look.
[[nodiscard]] std::string_view markOf(typedtree::Passing passing) noexcept;

/// The type of a function or value, which can have variables. It has its own table of types, so it can be
/// copied into the one of any file.
struct Scheme
{
    typedtree::TypeTable types; ///< The types that `type` is made of.
    typedtree::TypeId type {};  ///< The type. Its variables are numbered in the order of their first use.
    std::vector<std::vector<TypeLimit>>
        variables; ///< The limits of each variable, in the order of TypeLimit.
};

/// @param scheme A type.
/// @return The type as it is written in Endo, with the variables called `'a`, `'b` and so on, and then their
///         limits, if there are any: `list<'a> -> list<'a> with 'a: ordered`
[[nodiscard]] std::string toString(Scheme const& scheme);

} // namespace endo::frontend
