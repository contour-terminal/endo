// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

/// Reads small parts of commands as a shell does, to suggest what files write instead. A suggestion will be
/// pasted, so it parses and means the same. Where that is not certain, there is none, or one with `…`.
namespace endo::frontend::syntax
{

/// @param text A text.
/// @return A string of the language with this value.
[[nodiscard]] std::string quotedText(std::string_view text);

/// @param code A program.
/// @return Whether it parses.
[[nodiscard]] bool isCode(std::string code);

/// How many bytes of a source a hint repeats at most.
constexpr auto MaxRepeatedCode = std::size_t { 60 };

/// @param code A part of a source.
/// @return It as a hint repeats it: `…` if it is too long.
[[nodiscard]] constexpr std::string_view shownCode(std::string_view code) noexcept
{
    return code.size() <= MaxRepeatedCode ? code : std::string_view { "…" };
}

/// @param words The arguments of the prompt's `bind`, as they are written.
/// @return What a file writes instead: the function that does the same, if there is one.
[[nodiscard]] std::string bindInFileHint(std::span<std::string_view const> words);

/// A string `$'…'`.
struct DollarString
{
    std::string text;   ///< Its value.
    std::size_t length; ///< How many bytes of the source it takes, with the `$` and the quotes.
};

/// @param source The source from `$'` on.
/// @return The string, or nothing if its value is not known or it is too long to be repeated.
[[nodiscard]] std::optional<DollarString> readDollarString(std::string_view source);

/// Where the value of a variable comes from.
enum class VariableOrigin : uint8_t
{
    File,        ///< It is a name in the file.
    Environment, ///< It is a variable of the environment; a default replaces a missing one.
};

/// @param name The name of a variable.
/// @return Whether a value of a file can have this name, too. Reserved words and `_` cannot.
[[nodiscard]] bool canBeInFile(std::string_view name) noexcept;

/// @param name The name of a variable.
/// @param origin Where its value comes from.
/// @return An expression for the value, with `…` instead of a very long name.
[[nodiscard]] std::string variableExpression(std::string_view name, VariableOrigin origin);

/// @param name The name of a variable.
/// @return An expression for the value of this name in the file, or in the environment if it cannot be in the
///         file.
[[nodiscard]] std::string likelyExpression(std::string_view name);

/// @param inFile What to write for a value of the file; empty if there cannot be one.
/// @param inEnvironment What to write for a variable of the environment.
/// @return The hint.
[[nodiscard]] std::string originHint(std::string_view inFile, std::string_view inEnvironment);

/// What a word is to a shell.
enum class ShellWordRole : uint8_t
{
    Argument, ///< An argument, or the target of a redirect.
    Program,  ///< The name of a program. It cannot have patterns.
    Value,    ///< The value in `NAME=value` in front of a program, which becomes an expression.
};

/// What an apostrophe in a word is.
enum class Apostrophe : uint8_t
{
    Quote, ///< It starts a string.
    Text,  ///< It is a character like others, as in `it's`.
};

/// What a comma at the end of a word is.
enum class LastComma : uint8_t
{
    Text,      ///< It is a part of the word.
    Separator, ///< It stands behind the command, as in `(& a $B, 1)`.
};

/// How to read a word.
struct ShellWordContext
{
    ShellWordRole role = ShellWordRole::Argument; ///< What it is.
    char closer = '\0';                           ///< The closing bracket that ends the command, if any.
    LastComma lastComma = LastComma::Text;        ///< What a comma at its end is.
    Apostrophe apostrophe = Apostrophe::Quote;    ///< What an apostrophe is.
};

/// @param rest The source from some place in or behind a word on, up to the end of the line.
/// @param context How the word is read.
/// @return Whether the word ends there. A `\` at the end of the line ends it too.
[[nodiscard]] bool endsWord(std::string_view rest, ShellWordContext const& context) noexcept;

/// @param source The source from the start of a word on, up to the end of the line.
/// @return Whether a backslash stands in a `{a,b}` or `[a-z]` of the word. Files have nothing for it, since
///         no part of them can have quotes.
[[nodiscard]] bool hasEscapeInPattern(std::string_view source) noexcept;

/// What a part of a word is to a shell.
enum class ShellPieceKind : uint8_t
{
    Text,     ///< Text, without the quotes and backslashes.
    Variable, ///< The name of a variable.
    Home,     ///< A home directory: the name of the user, which can be empty.
    Pattern,  ///< Something that stands for several words, such as `*` or `{a,b}`, as it is written.
};

/// A part of a word.
struct ShellPiece
{
    ShellPieceKind kind; ///< What it is.
    std::string text;    ///< Its text.
};

/// A word as a shell reads it.
struct ShellWord
{
    ShellWordRole role = ShellWordRole::Argument; ///< What it is.
    std::vector<ShellPiece> pieces;               ///< Its parts. Two texts never follow each other.
    std::size_t length = 0;                       ///< How many bytes of the source it takes.
    bool isContinued = false;                     ///< Whether a `\` at the end of the line follows it.
};

/// @param source The source from the start of a word on, up to the end of the line.
/// @param context How to read it.
/// @return The word. Nothing if a shell would replace something else in it, if it is too long to be repeated,
///         and if a backslash stands before a letter or digit, which looks like a path of Windows.
[[nodiscard]] std::optional<ShellWord> readShellWord(std::string_view source,
                                                     ShellWordContext const& context);

/// @param word A word.
/// @param origin Where the values of its variables come from.
/// @return What files write for the same word; nothing if there is no such thing.
[[nodiscard]] std::optional<std::string> writtenInFile(ShellWord const& word, VariableOrigin origin);

/// @param word A word.
/// @return A hint that shows what files write for it; empty if there is no such thing.
[[nodiscard]] std::string hintFor(ShellWord const& word);

/// A command in `$(…)` or between backticks.
struct ShellSubstitution
{
    std::string expression;  ///< What files write instead, such as `(& date)?`; empty if there is no command.
    std::string_view behind; ///< The source behind it; empty if its end is not known.
};

/// Where a substitution stands.
enum class SubstitutionPlace : uint8_t
{
    Code,         ///< In no string.
    PlainString,  ///< In `"…"`.
    Interpolated, ///< In `$"…"`, where a `{` starts a value.
};

/// @param source The source from a `$(` or a backtick on, to the end of the line or further.
/// @param place Where it stands.
/// @return What files write instead.
[[nodiscard]] ShellSubstitution readSubstitution(std::string_view source, SubstitutionPlace place);

} // namespace endo::frontend::syntax
