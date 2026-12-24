// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/Analysis.hpp>
#include <frontend/check/Scheme.hpp>
#include <frontend/syntax/PromptLine.hpp>

namespace endo::ide
{

/// What fits at a place.
enum class CompletionPlace : uint8_t
{
    None,    ///< Nothing, as in a comment, in a string, or where a new name is made up.
    Program, ///< The name of a program or built-in command. At the prompt also what fits for Value, since the
             ///< first word of a line can be either.
    Argument, ///< An argument of a command.
    Path,     ///< The file of a redirect, as behind `>`.
    Variable, ///< The name of an environment variable, as behind `$`, `${` and `export` at the prompt.
    Value,    ///< What an expression or statement can start with.
    Function, ///< A function that takes the value in front of a `|>`.
    Member,   ///< What stands behind a dot, or in the list of an `open`.
    Field,    ///< A field of a record, in braces.
    Case,     ///< What a pattern in an arm can start with.
    Type,     ///< A type.
    Import,   ///< A module behind `import`.
    Open,     ///< A module behind `open`.
};

/// How a word of a command is written so far. What is inserted has to be written in the same way.
enum class WordQuotes : uint8_t
{
    None,         ///< Without quotes; a blank needs a backslash.
    Single,       ///< `'text`
    Double,       ///< `"text`
    Interpolated, ///< `$"text`
};

/// Whether the name of a field fits beside a value, as in `{ name }`, which can become a record or a block.
enum class FieldNames : uint8_t
{
    No,
    Possible,
};

/// Whether the name of a file fits beside a value.
enum class FileNames : uint8_t
{
    No,
    Possible, ///< Behind a `>` or `<` of the prompt, which can compare values or name a file.
};

/// What a completion at one place has to know.
struct CompletionSpot
{
    CompletionPlace place {}; ///< What fits here.
    /// The whole word around the place, which a completion replaces. It is empty if a new one starts here.
    frontend::SourceRange replaced;
    std::string written;      ///< What of it stands in front of the place, exactly as written.
    std::string prefix;       ///< The same without quotes and backslashes; `~` stays.
    WordQuotes quotes {};     ///< For Program, Argument and Path: the quotes that are open at the place.
    FieldNames fieldNames {}; ///< For Value.
    FileNames fileNames {};   ///< For Value.

    std::string command; ///< For Argument and Path: the name of the program.
    /// For Argument: those in front of it, without quotes. One that is not plain text, such as `(f x)`, is as
    /// it is written.
    std::vector<std::string> arguments;

    /// For Member, Case, Type, Import and Open: the path in front of the last dot, such as `Tools.Text`.
    /// Empty if there is none, or for Member if something else than a path stands there.
    std::string base;
    /// The type of the value in front of the dot for Member, of the record for Field, and of the value in
    /// front of the `|>` for Function. Nothing if it is not known, as for a module.
    std::optional<frontend::Scheme> type;
};

/// The name that completionSpotAt() puts at the place. No program has it.
inline constexpr auto CompletionName = std::string_view { "completionIsAskedForHere" };

/// Reads a text for completionSpotAt(): a whole file with an Analyzer, or for a line of the prompt the part
/// around the place.
/// @return The analysis; nothing if there is nothing at the place.
using Examine = std::function<std::optional<frontend::Analysis>(std::string text)>;

/// A place, and what it was found in.
struct FoundSpot
{
    CompletionSpot spot;                        ///< What the place is.
    std::optional<frontend::Analysis> analysis; ///< The text with CompletionName at the place.
};

/// Finds out what can stand at a place, in a file or in a line of the prompt. This is the only function that
/// says so. It puts a name at the place and lets the parser read that. So the parser decides what the place
/// is, also in unfinished text. If a quote is open in front of the place, it tries the text with that closed
/// too.
/// @param source The text.
/// @param position The place.
/// @param examine Reads the text with the name.
/// @param dialect Whether it is a file or a line of the prompt. There, the first word of a part is always a
///                Program: with the name in it, it is another word, so what stands behind it was read in
///                another way and says nothing.
/// @return What the place is.
[[nodiscard]] FoundSpot completionSpotAt(frontend::SourceLines const& source,
                                         frontend::SourcePosition position,
                                         Examine const& examine,
                                         frontend::syntax::Dialect dialect = frontend::syntax::Dialect::File);

} // namespace endo::ide
