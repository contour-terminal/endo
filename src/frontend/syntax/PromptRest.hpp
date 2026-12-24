// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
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
/// @param refused As for isOpenAtEnd().
/// @return What is open at its end. If there are several things, the one that comes last in RestEnd.
[[nodiscard]] RestEnd endOfRest(std::string_view source, WordScope const* refused = nullptr);

/// Finds what other shells write in a way that Endo can read as something else: the body of a function, whose
/// `{` can stand below `f ()`, and that of a `do` or `then` with a command behind it, where a line below
/// would be a command of its own.
/// @param source A text that does not run, also if its syntax is right.
/// @param line The next line.
/// @return Whether that belongs to such a body.
[[nodiscard]] bool isInShellBlock(std::string_view source, std::string_view line);

/// Part of a text, in bytes.
struct TextPart
{
    std::size_t start = 0; ///< Where it starts.
    std::size_t end = 0;   ///< Where it ends.
};

/// Finds the here-document or the string over several lines in something that is refused. Whoever reads its
/// lines as code finds strings and brackets in them that take what follows along.
/// @param source The text, from the start of what is refused on. What follows can be right.
/// @return The first such text together with all behind it that is refused, too; nothing if there is none or
///         if it has no end.
[[nodiscard]] std::optional<TextPart> refusedTextIn(std::string_view source);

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
