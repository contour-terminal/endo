// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/Analysis.hpp>
#include <ide/CompletionSpot.hpp>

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

/// What could stand at a place.
struct Completions
{
    CompletionSpot spot; ///< What the place is, and which word a candidate replaces.
    /// All that could stand there, whatever the word is so far, by rank and then by text. The caller chooses
    /// those that fit the word in the way that its user expects. In a command, the names of programs, files
    /// and options are for the caller to add: they do not come from the source.
    std::vector<Candidate> candidates;
};

/// Lists the modules in a folder: gets the folder as in an `import`, such as `Tools`, or nothing for the top.
using ModuleLister = std::function<std::vector<std::string>(std::string_view folder)>;

/// Finds what could stand at a place that is known already.
/// @param spot What the place is.
/// @param analysis The analysis that the spot was found in.
/// @param catalogue The built-in functions, the same as those of the analysis.
/// @param position The place.
/// @param modulesIn Lists what can be imported.
/// @return See Completions::candidates.
[[nodiscard]] std::vector<Candidate> candidatesAt(CompletionSpot const& spot,
                                                  frontend::Analysis const& analysis,
                                                  frontend::Catalogue const& catalogue,
                                                  frontend::SourcePosition position,
                                                  ModuleLister const& modulesIn);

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
