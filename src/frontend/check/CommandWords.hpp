// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/check/CommandBraces.hpp>
#include <frontend/syntax/Syntax.hpp>

/// What the words of a command stand for, as far as it is known before the program runs.
namespace endo::frontend
{

/// `~` or `~user` at the start of a word.
struct HomeOf
{
    std::string user; ///< The name; empty for the current user.
};

/// A part of a word that is only known when the program runs: a home directory, or the value in a hole of an
/// interpolated string.
using ComputedPart = std::variant<HomeOf, syntax::Expr const*>;

/// A part of an argument: a text, or the number of a computed part.
using Fragment = std::variant<std::string, std::size_t>;

/// Whether an argument is passed on or matched with the names of files.
enum class ArgumentUse : uint8_t
{
    Text,
    Pattern, ///< Its texts are written as in a `pattern` of the tree, so that quoted characters match only
             ///< themselves.
};

/// An argument that a word becomes.
struct ExpandedWord
{
    ArgumentUse use {};              ///< What it is used for.
    std::vector<Fragment> fragments; ///< Its parts, no two texts next to each other; none for an empty text.
};

/// @param word An argument that a word becomes.
/// @return Whether it is a text that starts with something computed. To a built-in command, such a text is
///         data: never an option, a `--`, or a `-` for the standard input (decision R158). A pattern is none,
///         since what it matches never looks like an option.
[[nodiscard]] bool isData(ExpandedWord const& word) noexcept;

/// The arguments that a word becomes.
struct ExpandedWords
{
    std::vector<ComputedPart> computed; ///< The computed parts, in the order in which they are written.
    std::vector<ExpandedWord> words;    ///< The arguments, at least one.
};

/// What can be wrong with a word.
enum class WordFault : uint8_t
{
    Range,          ///< `{a..b}` with something else than two integers or two letters.
    TooManyWords,   ///< Its braces make more than MostWords.
    CharacterClass, ///< It has a class of characters, such as `[[:alpha:]]`; these do not exist.
};

/// What is wrong with a word, and where.
struct WordError
{
    WordFault fault {}; ///< What is wrong.
    SourceRange range;  ///< The wrong part, or the whole word if it makes too many.
};

/// Expands the braces of a word and joins its texts.
///
/// In a pattern, `**` looks into folders in folders if it is all of a part of the path, and three stars or
/// more mean the same as one. So only a `**` that stands in one piece in the source is written as such:
/// other stars that come together become one, and those that a value could bring together become three.
/// @param word An argument of the kind Word, the name of a program or a target. It must outlive the result.
/// @return Its arguments.
[[nodiscard]] std::expected<ExpandedWords, WordError> expandWord(syntax::CommandArgument const& word);

/// Reports the mistakes in the words of all commands of a file that expandWord() finds.
/// @param file The file.
/// @param diagnostics Receives them.
/// @return Whether there are none.
[[nodiscard]] bool areWordsCorrect(syntax::File const& file, Diagnostics& diagnostics);

} // namespace endo::frontend
