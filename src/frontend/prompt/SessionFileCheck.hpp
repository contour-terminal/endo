// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <filesystem>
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

/// Checks a session file. It sees neither the names of the prompt nor those of other session files.
///
/// A name that a faulty statement defines means nothing from there on, also if an earlier statement has
/// defined it: whoever uses it is left out as well. So are the statements behind a here-document or a text
/// that a faulty statement leaves open, since they can be its lines.
/// @param source Its text.
/// @param path The file.
/// @param session The name of its tree.
/// @param catalogue The built-in functions and types.
/// @param modules Where its modules are; keeps the notices that were given.
/// @param onMistake What a mistake means.
[[nodiscard]] CheckedSessionFile checkSessionFile(std::string const& source,
                                                  std::filesystem::path const& path,
                                                  std::string session,
                                                  Catalogue const& catalogue,
                                                  SessionModules& modules,
                                                  OnMistake onMistake);

} // namespace endo::frontend
