// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <compare>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/SourcePosition.hpp>
#include <typedtree/Effects.hpp>
#include <typedtree/Tree.hpp>

/// What the headers of the prompt's front end share. See docs/internals/prompt.md.
namespace endo::frontend
{

/// Where definitions belong. The front end gives out all values but Prompt and Limit.
enum class Layer : uint32_t
{
    Prompt = 0,         ///< What is typed, `init.endo` and sourced files.
    Limit = UINT32_MAX, ///< No layer has it; it says how many there can be.
};

/// The files that run in the prompt's session.
enum class SessionFile : uint8_t
{
    Init,
    DirectoryConfig,
    Completer,
    Sourced
};

/// How the part before ended. The shell maps the engine's outcome: Completed is Succeeded; Failed and
/// CheckFailed are Failed; Cancelled, Exited and Abandoned are Stopped, after which nothing follows.
enum class PartEnd : uint8_t
{
    Succeeded,
    Failed,
    Stopped
};

/// What can be done with an input.
enum class InputStatus : uint8_t
{
    Empty,      ///< There is nothing to run.
    Incomplete, ///< More text is needed.
    Faulty,     ///< It has mistakes, and nothing of it runs.
    Ready,      ///< It can run. An init.endo or a config can have mistakes all the same, see leftOut().
    /// It can run as Ready can, but further lines can belong to it, such as an `else` below an `if`. An empty
    /// line ends it, or one that does not belong to it: see PromptFrontEnd::goesOnWith(). Only typed lines
    /// have it. look() says it also if the checks find a mistake, which a further line can mend.
    Open,
};

/// One tree to run.
struct PromptPart
{
    std::string session;  ///< The name of the tree, such as "session:17".
    Layer layer {};       ///< What its resources and variables belong to.
    SourceRange range;    ///< Its place in the input.
    typedtree::Tree tree; ///< The tree, of kind session.
    /// Modules that it needs, dependencies first. One can come again; the engine ignores a name that it has.
    std::vector<typedtree::Tree> modules;
    std::vector<Diagnostic> notices; ///< To show before it runs, such as where a module was found.
    /// What it does, with all that it calls, whether that is declared or not. What is not known counts as
    /// `process, state`. How the prompt shows a value is not in it. Nothing with EffectChecks::Off: then it
    /// may do anything.
    std::optional<typedtree::EffectSet> effects;
};

/// A definition that nothing can reach any more. The engine drops its value.
struct ReleasedDefinition
{
    std::string session; ///< The tree that defines it.
    std::string name;    ///< Its name as that tree exports it, such as "x:2".
    auto operator<=>(ReleasedDefinition const&) const = default;
};

/// What a name of a session file is.
enum class DefinedKind : uint8_t
{
    Function,
    Value,
    Property,
    Type,
    Module,
    EnvironmentVariable
};

/// A name that a session file brings to the prompt.
struct DefinedName
{
    std::string name;
    DefinedKind kind {};
    std::string type; ///< As text; empty for the last three kinds.
    auto operator<=>(DefinedName const&) const = default;
};

/// An import line, and the file that it leads to.
struct NeededImport
{
    std::string name;            ///< The name as in the line.
    std::filesystem::path found; ///< The path under which the module was found, with links.
    std::filesystem::path path;  ///< As ModuleSource::canonical() gives it.
    auto operator<=>(NeededImport const&) const = default;
};

/// A file that belongs to a session file, with its text.
struct NeededFile
{
    std::filesystem::path path; ///< As ModuleSource::canonical() gives it.
    std::string text;
    /// Of the session file itself its path as it was given, with links: its modules are looked for from
    /// there. Empty for a module.
    std::filesystem::path location;
    /// What it imports of the files that belong to the session file, sorted. The same files can have other
    /// meanings if two links swap their targets, so a decision about the files has to cover this too.
    std::vector<NeededImport> imports;
    bool operator==(NeededFile const&) const = default;
};

/// Why a statement is left out.
enum class LeftOutReason : uint8_t
{
    Faulty,      ///< It has a mistake.
    NeedsFaulty, ///< It uses a name that a faulty one defines.
};

/// A statement of init.endo or a config that does not run. diagnostics() has the message.
struct LeftOutStatement
{
    SourceRange range;
    LeftOutReason reason {};
    /// Whether nothing behind it counts either, also not what follows in other parts of the same file: it has
    /// a `<<` that is not understood.
    bool isToTheEnd = false;
};

/// The text of an earlier input.
struct PromptSource
{
    std::string file; ///< Empty for a typed line.
    std::string text; ///< Its whole text.
};
} // namespace endo::frontend
