// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include <frontend/Analysis.hpp>

namespace endo::ide
{

/// What a candidate is.
enum class CandidateKind : uint8_t
{
    Local,    ///< A parameter, or a name that is defined inside of a function or block.
    Value,    ///< A value at the top level or of a module.
    Function, ///< A function.
    Property, ///< A property.
    Type,     ///< A type.
    Case,     ///< A case of a union.
    Field,    ///< A field of a record.
    Module,   ///< A module.
    Keyword,  ///< A word of the language.
    Command,  ///< A command that Endo implements itself.
};

/// Something that could stand at a place.
struct Candidate
{
    std::string text;      ///< What to write.
    CandidateKind kind {}; ///< What it is.
    std::string type;      ///< Its type as it is shown; empty if it is not known or has none.
    std::string builtin; ///< Of a built-in function: its name in the catalogue, see documentationOfBuiltin().
    uint8_t rank = 0;    ///< The lower, the more likely it is meant.
};

/// What part of a command is written at a place.
enum class CommandPart : uint8_t
{
    Program,  ///< The name of the program.
    Argument, ///< An argument.
    File,     ///< The file of a redirect, as behind `>`.
};

/// Where in a command a place is.
struct CommandPlace
{
    CommandPart part {};      ///< What is written there.
    std::string program;      ///< The name of the program as written; empty while this itself is written.
    std::size_t argument = 0; ///< The number of the argument, counted from 1; 0 for the other parts.
    /// The whole part around the place, which a completed one replaces. It is empty if a new one starts here.
    frontend::SourceRange range;
    std::string text; ///< What of it stands in front of the place, exactly as written: with quotes and `~`.
};

/// What could stand at a place.
struct Completions
{
    /// The word around the place, which a candidate replaces. It is empty at a place without a word.
    frontend::SourceRange word;
    /// All that could stand there, whatever the word is so far, by rank and then by text. The caller chooses
    /// those that fit the word in the way that its user expects.
    std::vector<Candidate> candidates;
    /// Set in a command; then its range counts and not `word`, since a path is more than one word. The names
    /// of programs, files and options are for the caller to add: they do not come from the source.
    std::optional<CommandPlace> command;
};

/// Finds what could stand at a place in a source, which can be incomplete anywhere.
///
/// It puts a name at the place and analyses the result. So the parser and the checker decide what can stand
/// there, and what they know about unfinished source is known here.
/// @param analyzer Analyses the source, and knows the modules.
/// @param catalogue The built-in functions, the same as those of the analyzer.
/// @param path The path of the file, see Analyzer::analyze().
/// @param lines Its text.
/// @param position The place.
/// @return The candidates; none in comments, in strings and where a new name is made up.
[[nodiscard]] Completions completionsAt(frontend::Analyzer& analyzer,
                                        frontend::Catalogue const& catalogue,
                                        std::filesystem::path const& path,
                                        frontend::SourceLines const& lines,
                                        frontend::SourcePosition position);

} // namespace endo::ide
