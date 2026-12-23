// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <unordered_map>

#include <frontend/catalogue/BuiltinCommands.hpp>
#include <frontend/syntax/Syntax.hpp>

namespace endo::frontend
{

/// Where a command stands. This decides whether it prints, and what happens if it fails.
enum class CommandPlace : uint8_t
{
    Value,     ///< In parentheses, as the value of a name or as an argument: it gives what it prints.
    Result,    ///< The last line of a function: it prints, and the function gives its result.
    Statement, ///< Any other line: it prints, and a failure leaves the function, `try` or file.
};

/// Finds the place of every command in a file.
///
/// Branches, arms, blocks and the body of a `try … finally` have the place of the whole. The body of a
/// `try … with` whose value is not used elsewhere is a statement, since the `try` handles its error.
/// If that body ends in a command, the arms are statements too, since none of them gives a value.
/// Parentheses always make a Value of what is in them.
/// @param file The file.
/// @return The places, by the nodes of the commands.
[[nodiscard]] std::unordered_map<syntax::NodeId, CommandPlace> commandPlacesIn(syntax::File const& file);

/// @param stage A stage of a command.
/// @return The built-in command that it runs, or null if it is an external program.
[[nodiscard]] BuiltinCommand const* builtinCommandOf(syntax::ProgramStage const& stage) noexcept;

} // namespace endo::frontend
