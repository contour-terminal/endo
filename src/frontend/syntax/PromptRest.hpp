// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/syntax/WordScope.hpp>

/// What can still be told about a line that has a mistake, from its text alone.
namespace endo::frontend::syntax
{

/// Finds out whether a text with a mistake ends inside of something, so that the next line belongs to it
/// whatever that says: a here-document, a string, a bracket, a comment, a loop or branch as other shells
/// write them, or behind a `\` or an operator such as `&&`. In doubt it does, since text that was typed as
/// data must never run as a command. An empty line ends a bracket, a comment, a loop and a branch, so that
/// one bracket too many does not take all that follows. It does not end a here-document or a string.
/// @param source The text, from the start of a line on.
/// @return Whether something is open at its end.
/// @param refused For a line that is refused: the names in scope, which tell whether a `<<` with a blank
///                behind it composes functions. Null for a line that is right.
[[nodiscard]] bool isOpenAtEnd(std::string_view source, WordScope const* refused = nullptr);

/// What is open at the end of a text.
enum class RestEnd : uint8_t
{
    Closed,         ///< Nothing.
    BehindOperator, ///< An operator such as `&&` or a word such as `then`, which needs something behind it.
    InBracket,      ///< A bracket. An empty line ends it.
    InBody, ///< A `{` at the end of its line, not of a function of another shell. An empty line does not end
            ///< it.
    InText, ///< A here-document, a string, a comment, a `\` at the end or a block of another shell.
};

/// @param source The same text as for isOpenAtEnd(). A line break at its end counts as an empty line.
/// @return What is open at its end. If there are several things, the one that comes last in RestEnd.
[[nodiscard]] RestEnd endOfRest(std::string_view source);

/// Something in a text that has a start, but no end.
struct Unclosed
{
    std::string what;    ///< What it is, such as `'('`.
    std::string problem; ///< What is wrong, such as `has no ')'`.
    uint32_t line {};    ///< The line of the text in which it starts, counted from 1.
};

/// @param source The same text as for isOpenAtEnd().
/// @return The first thing that has no end, also if an empty line has ended the search for it.
/// @param refused As for isOpenAtEnd().
[[nodiscard]] std::optional<Unclosed> unclosedIn(std::string_view source, WordScope const* refused = nullptr);

/// Finds what a text would define if it had no mistake.
/// @param source The text, from the start of a part on.
/// @return For each part that is a `let`, `type` or `module` the names that it defines, in order. The first
///         entry is that of the part at the start, and is empty if that defines nothing.
[[nodiscard]] std::vector<std::vector<std::string>> definitionsIn(std::string_view source);

} // namespace endo::frontend::syntax
