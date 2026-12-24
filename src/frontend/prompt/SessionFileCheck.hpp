// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/SessionPart.hpp>
#include <frontend/prompt/PromptCheck.hpp>
#include <frontend/prompt/PromptTypes.hpp>
#include <frontend/prompt/SessionModules.hpp>

namespace endo::frontend
{

/// What becomes of a session file with a mistake.
enum class OnMistake : uint8_t
{
    LeaveOut,   ///< Every statement runs that is correct and needs no faulty one.
    RunNothing, ///< The file does not run.
};

/// A session file that was checked.
struct CheckedSessionFile
{
    /// The file as one part. It has no tree if nothing of it runs.
    CheckedPart checked;
    SessionModules::Loaded loaded;         ///< The modules that it imports.
    std::vector<LeftOutStatement> leftOut; ///< What does not run, in the order of the places.
    /// The names that the statements that do not run would define.
    std::vector<std::string> undefined;
    SourceRange range; ///< From its first statement to its last one.
};

/// @param file A session file that was checked.
/// @param catalogue The built-in functions and types.
/// @return The names that it brings to the prompt, in the order of its text: those that it defines, without
///         private ones, and what it imports and opens. Behind them the variables of the environment that its
///         modules set.
[[nodiscard]] std::vector<DefinedName> namesBroughtBy(CheckedPart const& file, Catalogue const& catalogue);

/// Checks a session file. It sees neither the names of the prompt nor those of other session files.
///
/// A name that a faulty statement defines means nothing from there on, also if an earlier statement has
/// defined it, or an earlier `open` brings it: whoever uses it is left out as well. So are the statements
/// behind a here-document or a text that a faulty statement leaves open, since they can be its lines.
/// @param source Its text.
/// @param path The file.
/// @param session The name of its tree.
/// @param catalogue The built-in functions and types.
/// @param modules Where its modules are; keeps the notices that were given.
/// @param access What it can do with the properties of the shell. Its path does not tell, since `source` runs
///               files with any name.
/// @param onMistake What a mistake means.
/// @param read See SessionModules::load().
[[nodiscard]] CheckedSessionFile checkSessionFile(std::string const& source,
                                                  std::filesystem::path const& path,
                                                  std::string session,
                                                  Catalogue const& catalogue,
                                                  SessionModules& modules,
                                                  PropertyAccess access,
                                                  OnMistake onMistake,
                                                  ReadImports const* read = nullptr);

} // namespace endo::frontend
