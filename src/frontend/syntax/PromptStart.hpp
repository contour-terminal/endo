// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include <frontend/syntax/WordScope.hpp>

/// What a part of a line at the prompt starts with: rules D2 of docs/internals/prompt.md.
namespace endo::frontend::syntax
{

/// What a part is, as far as its start tells.
enum class StartKind : uint8_t
{
    Nothing,        ///< It is empty, or a comment.
    Construct,      ///< A construct of the language, such as `let` or `if`.
    Command,        ///< A program or a built-in command.
    Value,          ///< An expression.
    UnitCall,       ///< A function `unit -> T`, which is called although nothing says so.
    VariadicCall,   ///< A function with `...rest`, whose arguments are words.
    StructuredList, ///< `ls` or `ps` alone or in front of a `|>`: the function that gives a list.
    Assignment,     ///< `name <- value`.
    Variables,      ///< `NAME=value`, usually with a command behind it.
    Export,         ///< `export`.
    Exit,           ///< `exit`.
    Truth,          ///< `true` or `false` alone, which are commands.
    Ambiguous,      ///< An error: it can be read in two ways, or in none.
};

/// What a part starts with.
struct PromptStart
{
    StartKind kind {};   ///< What it is.
    std::string message; ///< For Ambiguous: what is wrong.
    std::string hint;    ///< For Ambiguous: how to write each reading.
};

/// Finds out what a part is. A part with dropped syntax is Ambiguous, with the replacement as its hint; a
/// command of another shell is a Command, which the parser then reports.
/// @param text The source from the first character of the part to the end of the line.
/// @param scope The names in scope.
/// @return What it starts with.
[[nodiscard]] PromptStart classifyStart(std::string_view text, WordScope const& scope);

} // namespace endo::frontend::syntax
