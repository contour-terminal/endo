// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <variant>

#include <typedtree/Tree.hpp>

/// What a name in a program refers to.
namespace endo::frontend
{

using typedtree::BuiltinRef;
using typedtree::ImportRef;
using typedtree::LocalRef;
using typedtree::TopLevelRef;

/// The module of the built-in types, also of those that are part of the language.
inline constexpr auto BuiltinModule = std::string_view { "builtin" };

/// Refers to a type. As a function, `f64 n` or `Port x`, it converts to that type.
struct TypeRef
{
    std::string module; ///< Its module in the whole program; BuiltinModule, or empty for this file.
    std::string name;   ///< Its name in there; `Inner.T` for one of an inline module.
    auto operator<=>(TypeRef const&) const = default;
};

/// Refers to a case of a union.
struct CaseRef
{
    TypeRef type;     ///< The union.
    std::string name; ///< The case.
    auto operator<=>(CaseRef const&) const = default;
};

/// Refers to the function `tryPort`, which gives a value of the type `Port`, or `None` if its condition does
/// not hold.
struct TryRef
{
    TypeRef type; ///< The type.
    auto operator<=>(TryRef const&) const = default;
};

/// Refers to a name that only conditions can use: `self`, `result`, or a parameter of a function type.
struct ConditionRef
{
    std::string name; ///< The name.
    auto operator<=>(ConditionRef const&) const = default;
};

/// What a name refers to.
using Target =
    std::variant<LocalRef, TopLevelRef, ImportRef, BuiltinRef, TypeRef, CaseRef, TryRef, ConditionRef>;

/// @param target What a name refers to.
/// @return Whether it is the function `exit`, which never returns.
[[nodiscard]] inline bool isExit(Target const& target)
{
    auto const* const builtin = std::get_if<BuiltinRef>(&target);
    return builtin != nullptr && builtin->name == "exit";
}

/// A function that is written like a field of its argument: `xs.length` for `length xs`.
struct MemberUse
{
    Target function;       ///< The function. Its type arguments are stored for the node of the Field.
    uint32_t receiver = 0; ///< Which of its parameters takes the value in front of the dot.
};

} // namespace endo::frontend
