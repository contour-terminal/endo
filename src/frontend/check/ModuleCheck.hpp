// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/EffectRules.hpp>
#include <frontend/check/FileKind.hpp>
#include <frontend/check/ImportGraph.hpp>
#include <frontend/check/Inference.hpp>
#include <frontend/check/Modules.hpp>
#include <frontend/check/NameTable.hpp>
#include <frontend/check/NotChecked.hpp>
#include <frontend/check/Ownership.hpp>
#include <frontend/check/SessionPart.hpp>
#include <frontend/syntax/Syntax.hpp>
#include <typedtree/Effects.hpp>
#include <typedtree/Tree.hpp>

/// The steps that check one file or module, for those who check whole programs.
namespace endo::frontend
{

/// What came out for one file.
struct CheckResult
{
    std::string file; ///< Its name: as it was given, or the whole path of a module.
    /// The name by which the trees of the program refer to it, see ImportedModule::name; empty for the file
    /// that was asked for.
    std::string module;
    std::string source; ///< Its text, for formatDiagnostic().
    /// Its tree. Absent if the file or a module that it needs has an error, and if the file uses something
    /// that is not supported yet: then `notSupported` has an entry that says what.
    /// The results of several calls can share it.
    std::shared_ptr<typedtree::Tree const> tree;
    std::vector<Diagnostic> diagnostics; ///< Everything that was found in it.
    /// What waits for a proof or is only read, in the order of the places. Without `effects`, nobody has
    /// looked for loops and recursions, and a `decreases` counts as a clause.
    std::vector<Waiting> waiting;
    std::vector<NotSupported> notSupported;   ///< Why there is no tree, in the order of the places.
    std::vector<SourceRange> manualResources; ///< Every `let manual`.
    /// The names of the modules with errors that it needs, directly or not, in alphabetical order. Their
    /// errors are in the results for them.
    std::vector<std::string> faultyModules;
    /// What its top-level code does, with all that it calls. Nothing if that is not known: effects are not
    /// checked, or there is an error in types.
    std::optional<typedtree::EffectSet> effects;
    /// Where it declares or has `process` or `diverge`, in the order of the places. Without
    /// `effects`, only what it declares is known.
    std::vector<EffectUse> unlimitedEffects;
    /// What it says about its proof; nothing if it says nothing. With `requires proof` it must not run before
    /// all of it and of the modules that it needs is proven.
    std::optional<syntax::ProofLine> proof = std::nullopt;

    /// @return Whether the file and all modules that it needs have no errors.
    [[nodiscard]] bool isCorrect() const;
};

/// Whether a text is UTF-8.
enum class Readable : uint8_t
{
    No,
    Yes,
};

/// @param source The text of a file.
/// @return Whether it is UTF-8. Of any other text, nothing is known.
[[nodiscard]] Readable readabilityOf(std::string_view source);

/// @return A copy of what was reported.
[[nodiscard]] std::vector<Diagnostic> listOf(Diagnostics const& diagnostics);

/// @return Whether there is an error among diagnostics.
[[nodiscard]] bool haveErrors(std::span<Diagnostic const> diagnostics);

/// A file that went through all checks.
struct CheckedFile
{
    TypedFile typed;     ///< The file with its types.
    Ownership ownership; ///< Who finishes which value in it.
};

/// What a part of a session file sees of the parts in front of it.
struct EarlierNames
{
    NameTable const& table; ///< The names.
    /// Gives the sessions and modules among them that a file uses.
    std::function<ModuleExports(ResolvedFile const&)> exportsFor;
    std::set<TypeName> const& types; ///< The types among them.
    ModuleExports const& records;    ///< The sessions that define the records among those.
};

/// Whether all statements of a file are there when it is checked.
enum class FileExtent : uint8_t
{
    Whole,
    Part, ///< Others can use what seems to be unused.
};

/// How the effects and endings of a file are checked. Without defaults, so that each caller decides.
struct EffectStep
{
    EffectChecks checks {};     ///< Whether they are.
    EffectPlace place {};       ///< What the file has to declare.
    ImportedModules modules {}; ///< Whether the modules that it imports have no errors.
    FileExtent extent {};       ///< Whether statements are missing.
};

/// Finds out the effects of a file and compares them with what it declares.
/// @param file The file, which has no errors. Gets its effects and endings, unless a module with errors does
/// not
///             tell its own.
/// @param ownership Who finishes which value in it.
/// @param step How to check it. With EffectChecks::Off, nothing happens.
/// @param catalogue The built-in functions and types.
/// @param imported The modules, sessions and records that it uses.
/// @param diagnostics Receives what is wrong or suspicious.
void examineEffects(TypedFile& file,
                    Ownership const& ownership,
                    EffectStep const& step,
                    Catalogue const& catalogue,
                    ModuleExports const& imported,
                    Diagnostics& diagnostics);

/// @param file A file.
/// @return What its top-level code does, with all that it calls: what that declares, and what it really does
/// as
///         far as that is known. Nothing if nobody has looked, or if a module has errors.
[[nodiscard]] std::optional<typedtree::EffectSet> topLevelEffectsOf(TypedFile const& file);

/// Runs the steps between the loading of the imports and the lowering.
/// @param file The file.
/// @param source Its text.
/// @param kind What kind of file it is.
/// @param access What it can do with the shell.
/// @param catalogue The built-in functions and types.
/// @param imported What it imports.
/// @param diagnostics Receives the errors. If the text is no UTF-8, that is the only one in the end.
/// @param effects How its effects are checked. It gets them only if it has no other errors, and not if a
///                module with errors does not tell its own.
/// @param earlier If the file is a part of a session file, what it sees of the others; else null. Then its
///                private names are there for the later parts, and are not reported as unused.
/// @return The file with its types.
[[nodiscard]] CheckedFile checkFile(syntax::File file,
                                    std::string_view source,
                                    typedtree::FileKind kind,
                                    FileAccess access,
                                    Catalogue const& catalogue,
                                    ModuleExports const& imported,
                                    Diagnostics& diagnostics,
                                    EffectStep effects,
                                    EarlierNames const* earlier = nullptr);

/// Runs these steps for a module.
/// @param module The module. Gets all its diagnostics, and loses its syntax tree to the result.
/// @param catalogue The built-in functions and types.
/// @param imported What it imports.
/// @param effects See checkFile().
/// @return The module with its types.
[[nodiscard]] CheckedFile checkModuleFile(ImportedModule& module,
                                          Catalogue const& catalogue,
                                          ModuleExports const& imported,
                                          EffectStep effects);

/// @param file A module that went through checkModuleFile().
/// @param module The same module, for its name and its text.
/// @param imported What it imports.
/// @return What other files can know about it; without content if its text cannot be read. Never null.
[[nodiscard]] std::shared_ptr<ModuleInterface const> sharedInterfaceOf(TypedFile const& file,
                                                                       Ownership const& ownership,
                                                                       ImportedModule const& module,
                                                                       ModuleExports const& imported);

/// Fills in the result for a file: what waits for a proof, its effects, and the tree or the reason why there
/// is none.
/// @param result Has the names, the text, the diagnostics and the faulty modules.
/// @param file The file with its types.
/// @param ownership Who finishes which value in it.
/// @param catalogue The built-in functions and types.
/// @param imported What it imports.
/// @param part See lower().
void completeResult(CheckResult& result,
                    TypedFile const& file,
                    Ownership const& ownership,
                    Catalogue const& catalogue,
                    ModuleExports const& imported,
                    SessionPart const* part);

} // namespace endo::frontend
