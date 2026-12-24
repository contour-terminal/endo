// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/EffectRules.hpp>
#include <frontend/check/ImportGraph.hpp>
#include <frontend/check/Inference.hpp>
#include <frontend/check/Modules.hpp>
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

/// How the effects and endings of a file are checked.
struct EffectSettings
{
    EffectChecks checks = EffectChecks::Off; ///< Whether they are.
    EffectPlace place = EffectPlace::File;   ///< What the file has to declare.
    /// Whether the modules that it imports have no errors.
    ImportedModules modules = ImportedModules::Right;
};

/// Runs the steps between the loading of the imports and the lowering.
/// @param file The file.
/// @param source Its text.
/// @param kind What kind of file it is.
/// @param access What it can do with the properties of the shell.
/// @param catalogue The built-in functions and types.
/// @param imported What it imports.
/// @param diagnostics Receives the errors. If the text is no UTF-8, that is the only one in the end.
/// @param effects How its effects are checked. It gets them only if it has no other errors, and not if a
///                module with errors does not tell its own.
/// @return The file with its types.
[[nodiscard]] CheckedFile checkFile(syntax::File file,
                                    std::string_view source,
                                    typedtree::FileKind kind,
                                    PropertyAccess access,
                                    Catalogue const& catalogue,
                                    ModuleExports const& imported,
                                    Diagnostics& diagnostics,
                                    EffectSettings const& effects = {});

/// Runs these steps for a module.
/// @param module The module. Gets all its diagnostics, and loses its syntax tree to the result.
/// @param catalogue The built-in functions and types.
/// @param imported What it imports.
/// @param effects How its effects are checked.
/// @return The module with its types.
[[nodiscard]] CheckedFile checkModuleFile(ImportedModule& module,
                                          Catalogue const& catalogue,
                                          ModuleExports const& imported,
                                          EffectSettings const& effects = {});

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
