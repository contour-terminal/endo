// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>

#include <frontend/syntax/WordScope.hpp>

/// Tells calculations from words and arguments of commands: what `x-1`, `x *` and `x > a` can be.
namespace endo::frontend::syntax
{

/// @return The longest start of a text that is a name in scope, and what it means; an empty name if there is
///         none.
[[nodiscard]] std::pair<std::string_view, WordMeaning> longestName(std::string_view text,
                                                                   WordScope const& scope);

/// @return A text without the fields and indices at its start, such as `.name[0]`.
[[nodiscard]] std::string_view behindAccess(std::string_view text);

/// What can stand in a calculation that is written without blanks.
enum class Operands : uint8_t
{
    Numbers,    ///< Only numbers.
    UserValues, ///< Also values of the user. For words with a `/`, since folders have names of functions.
    AllValues,  ///< Also values of the library and calls such as `f(3)`.
};

/// Reads a calculation without blanks, as `3*x`. It needs at least one operator.
/// @param text A text that may start with one.
/// @param scope The names in scope.
/// @param operands What can stand in it.
/// @return What follows it; nothing if the first word is something else. An operand in parentheses or quotes
///         is not read any more.
[[nodiscard]] std::optional<std::string_view> behindCalculation(std::string_view text,
                                                                WordScope const& scope,
                                                                Operands operands);

/// @param text What follows a value and blanks, from an operator on.
/// @param scope The names in scope.
/// @return Whether a program could be meant in front of it: `> out.txt` can be a redirect, `*` a pattern,
/// `..` a
///         folder and `-` the standard input.
[[nodiscard]] bool readsAsArgument(std::string_view text, WordScope const& scope);

/// @param text What follows a value, with the blanks in front.
/// @param scope The names in scope.
/// @return Whether the value goes on as an expression or ends there. Otherwise the text looks like the
/// arguments
///         of a program, or it cannot be told.
[[nodiscard]] bool goesOnAsValue(std::string_view text, WordScope const& scope);

} // namespace endo::frontend::syntax
