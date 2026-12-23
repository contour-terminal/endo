// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string>
#include <string_view>
#include <vector>

/// What can still be told about a line that has a mistake, from its text alone.
namespace endo::frontend::syntax
{

/// Finds out whether a text with a mistake ends inside of something, so that the next line belongs to it
/// whatever that says: a here-document, a string, a bracket, a comment, a loop or branch as other shells
/// write them, or behind a `\` or an operator such as `&&`. In doubt it does, since text that was typed as
/// data must never run as a command.
/// @param source The text, from the start of a line on.
/// @return Whether something is open at its end.
[[nodiscard]] bool isOpenAtEnd(std::string_view source);

/// Finds what a text would define if it had no mistake.
/// @param source The text, from the start of a part on.
/// @return For each part that is a `let`, `type` or `module` the names that it defines, in order. The first
///         entry is that of the part at the start, and is empty if that defines nothing.
[[nodiscard]] std::vector<std::vector<std::string>> definitionsIn(std::string_view source);

} // namespace endo::frontend::syntax
