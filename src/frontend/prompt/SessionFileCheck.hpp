// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <vector>

#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/EffectRules.hpp>
#include <frontend/check/FileKind.hpp>
#include <frontend/check/SessionPart.hpp>
#include <frontend/prompt/PromptCheck.hpp>
#include <frontend/prompt/PromptScope.hpp>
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

/// How a session file is checked.
struct SessionFileRules
{
    FileAccess access; ///< What it can do with the shell. Its path does not tell, since `source` runs files
                       ///< with any name.
    OnMistake onMistake {};  ///< What a mistake means.
    EffectChecks effects {}; ///< Whether effects and endings are checked.
    EffectPlace place {};    ///< What it has to declare: LoadedSession or File.
};

/// A session file that was checked, or a part of one.
struct CheckedSessionFile
{
    /// The file as one part. It has no tree if nothing of it runs.
    CheckedPart checked;
    SessionModules::Loaded loaded; ///< The modules that it imports.
    /// What does not run, in the order of the places. Of one part among several, see SessionFileParts::end().
    std::vector<LeftOutStatement> leftOut;
    /// The names that the statements that do not run would define.
    std::vector<std::string> undefined;
    /// The values that only the later parts of the file see, by their names in the interface.
    std::vector<std::string> privateNames;
    SourceRange range; ///< From its first statement to its last one.
};

/// @param file A session file that was checked.
/// @param catalogue The built-in functions and types.
/// @return The names that it brings to the prompt, in the order of its text: those that it defines, without
///         private ones, and what it imports and opens.
[[nodiscard]] std::vector<DefinedName> namesBroughtBy(CheckedPart const& file, Catalogue const& catalogue);

/// A session file that is checked part by part. A part ends behind each statement of the top level that runs
/// other files with `source`, so that the rest sees what these define. All others are one part.
///
/// The mistakes in the syntax are known from the start, with all that they take along. The other ones show
/// when their part is checked.
class SessionFileParts
{
  public:
    /// See checkSessionFile(). All references but the text and the path must outlive this object.
    SessionFileParts(std::string const& source,
                     std::filesystem::path const& path,
                     Catalogue const& catalogue,
                     SessionModules& modules,
                     SessionFileRules const& rules,
                     ReadImports const* read = nullptr);
    SessionFileParts(SessionFileParts const&) = delete;
    SessionFileParts(SessionFileParts&&) = delete;
    SessionFileParts& operator=(SessionFileParts const&) = delete;
    SessionFileParts& operator=(SessionFileParts&&) = delete;
    ~SessionFileParts();

    /// @return Whether the file runs others. Then there can be several parts, and end() has something to say.
    [[nodiscard]] bool runsOthers() const noexcept;

    /// Checks the next part.
    /// @param session The name of its tree.
    /// @param earlier The names of the parts in front of it, and of the files that these have run. Only
    /// needed
    ///                if runsOthers().
    /// @return The part. If a mistake means that nothing runs, that is about the whole rest.
    [[nodiscard]] CheckedSessionFile next(std::string session, PromptScope const* earlier);

    /// @return Whether next() has checked all of the file.
    [[nodiscard]] bool isAtEnd() const noexcept;

    /// Tells what the files that the last part has run define.
    /// @param names Their names.
    void noteDefined(std::set<std::string, std::less<>> names);

    /// Tells that a file that the last part has asked for did not run to its end, since it has a mistake. The
    /// statement with the `source` counts as faulty then. Comes behind noteDefined().
    /// @param names What the file should have defined, but did not.
    void noteFaultyFile(std::span<std::string const> names);

    /// @return The names that the parts would define that were not checked.
    [[nodiscard]] std::vector<std::string> restOfNames() const;

    /// @return Where these parts stand; nothing if there are none.
    [[nodiscard]] std::optional<SourceRange> rest() const;

    /// What can only be said about the whole file, if it had several parts.
    struct Summary
    {
        std::vector<LeftOutStatement> leftOut;
        std::vector<Diagnostic> diagnostics;
    };

    /// For the end, also if the file ends early.
    [[nodiscard]] Summary end();

  private:
    struct Contents;

    std::unique_ptr<Contents> _contents; ///< Never null.
};

/// Checks a session file that is one part, since it can run no others. It sees neither the names of the
/// prompt nor those of other session files.
///
/// A name that a faulty statement defines means nothing from there on, also if an earlier statement has
/// defined it, or an earlier `open` brings it: whoever uses it is left out as well. So are the statements
/// behind a here-document or a text that a faulty statement leaves open, since they can be its lines.
/// @param source Its text.
/// @param path The file.
/// @param session The name of its tree.
/// @param catalogue The built-in functions and types.
/// @param modules Where its modules are; keeps the notices that were given.
/// @param rules How it is checked.
/// @param read See SessionModules::load().
[[nodiscard]] CheckedSessionFile checkSessionFile(std::string const& source,
                                                  std::filesystem::path const& path,
                                                  std::string session,
                                                  Catalogue const& catalogue,
                                                  SessionModules& modules,
                                                  SessionFileRules const& rules,
                                                  ReadImports const* read = nullptr);

} // namespace endo::frontend
