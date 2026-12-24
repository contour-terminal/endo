// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <set>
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
#include <frontend/syntax/Syntax.hpp>
#include <typedtree/Tree.hpp>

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

/// What is known about a file before it is lowered, also if it has errors. It can be moved; nothing in it
/// refers to the Checker.
struct ExaminedFile
{
    std::string name;       ///< Its name, as it was given.
    std::string source;     ///< Its text.
    TypedFile typed;        ///< The file with its syntax tree, targets and types.
    ModuleExports imported; ///< What the modules offer that it imports, by their names in this file.
    /// The modules that it needs, directly or not, with their paths, sources and syntax trees. Their
    /// diagnostics are all that was found in them.
    ImportGraph modules;
    std::vector<Diagnostic> diagnostics; ///< What was found in the file itself.
    /// The names of the modules with errors, see CheckResult::faultyModules. Errors that only the
    /// lowering finds do not count.
    std::vector<std::string> faultyModules;
    EffectChecks effects = EffectChecks::Off; ///< Whether effects and endings were checked.
};

/// Checks files of the strict language, from their text to the typed tree.
///
/// It keeps what other files can know about a module, so that a module is checked once for all files that
/// import it. If its text, its name in the program or a module that it imports differs, it is checked again:
/// types are told apart by the names of their modules, and these belong to one program. Of each file, only
/// what belongs to its latest text is kept.
class Checker
{
  public:
    /// @param catalogue The built-in functions and types; must outlive this object.
    /// @param modules Finds the modules; must outlive this object. It is asked anew in every call, so files
    ///                can change in between.
    /// @param effects Whether effects and endings are checked.
    Checker(Catalogue const& catalogue, ModuleSource& modules, EffectChecks effects = DefaultEffectChecks);
    ~Checker();
    Checker(Checker const&) = delete;
    Checker(Checker&&) = delete;
    Checker& operator=(Checker const&) = delete;
    Checker& operator=(Checker&&) = delete;

    /// Checks a file and the modules that it needs.
    ///
    /// The result does not depend on earlier calls: it has all errors, each one once. The errors of a module
    /// are there again for every program that needs it, and who checks several has to merge them.
    /// @param source The text of the file.
    /// @param path Its path as the user gave it. An empty one stands for the prompt.
    /// @return The result for the file, followed by those for all modules that it needs, in the order in
    ///         which they initialise.
    [[nodiscard]] std::vector<CheckResult> check(std::string source, std::filesystem::path const& path);

    /// Does the same up to the rules, without lowering, for tools that show what is known about a file. This
    /// result does not depend on earlier calls either: it has all errors of the file and of each module.
    /// @param source The text of the file.
    /// @param path Its path as the user gave it. An empty one stands for the prompt.
    /// @return What is known. Only the file itself and modules that are new or different are checked.
    [[nodiscard]] ExaminedFile examine(std::string source, std::filesystem::path const& path);

    /// @return How many times a module was checked, without the files that were asked for.
    [[nodiscard]] std::size_t checkedModules() const noexcept { return _checkedModules; }

    /// @return How many modules are kept, each one counted for every way in which programs see it.
    [[nodiscard]] std::size_t keptModules() const noexcept { return _interfaces.size(); }

  private:
    /// Whether a text is UTF-8.
    enum class Readable : uint8_t
    {
        No,
        Yes,
    };

    /// The interface of a known module, and those of the modules that it imports.
    struct Interface
    {
        std::shared_ptr<ModuleInterface const> interface;
        std::vector<ModuleInterface const*> needs;
    };

    /// A module as one program sees it, and what came out.
    struct KnownModule
    {
        std::string name;   ///< Its name in the program.
        std::string source; ///< Its text.
        std::vector<Diagnostic>
            loading; ///< What was reported while it was loaded, such as a circular import.
        std::vector<ModuleInterface const*> needs;        ///< See Imports::needs.
        std::shared_ptr<ModuleInterface const> interface; ///< See ProgramModule::interface.
        Readable readable {};                             ///< Whether its text can be read.
        /// Everything that was found before the lowering.
        Diagnostics diagnostics;
        std::optional<CheckResult> result; ///< Its whole result; nothing if only examine() has asked for it.
    };

    /// A module of the program at hand.
    struct ProgramModule
    {
        /// What other files can know about it; never null. It also tells two versions of a module apart.
        std::shared_ptr<ModuleInterface const> interface;
        Readable readable {}; ///< Whether its text can be read. Otherwise the interface is empty.
        std::set<std::string>
            faulty; ///< The names of the files with errors among it and those that it needs.
    };

    /// What a file imports.
    struct Imports
    {
        ModuleExports exports; ///< What it can know about the modules, without those that cannot be read.
        /// The interfaces of all modules, ordered by their names in the file. Those that are the same for two
        /// programs are the same objects.
        std::vector<ModuleInterface const*> needs;
        std::set<std::string> faulty; ///< The names of the files with errors among them and what they need.
    };

    /// @param names The imports of a file, as in ImportGraph.
    /// @param modules The modules of the program so far.
    [[nodiscard]] static Imports importsOf(ModuleImports const& names,
                                           std::vector<ProgramModule> const& modules);

    /// Checks a file and the modules that it needs, without lowering the file.
    /// @param results Receives the results for the modules, with their trees; null if nobody needs them.
    [[nodiscard]] ExaminedFile examineWith(std::string source,
                                           std::filesystem::path const& path,
                                           std::vector<CheckResult>* results);

    /// Runs the steps between the loading of the imports and the lowering.
    /// @param file The file.
    /// @param source Its text.
    /// @param kind What kind of file it is.
    /// @param access What it can do with the properties of the shell.
    /// @param place What effects it has to declare.
    /// @param imports What it imports.
    /// @param diagnostics Receives the errors. If the text is no UTF-8, that is the only one in the end.
    /// @return The file with its types.
    [[nodiscard]] TypedFile runSteps(syntax::File file,
                                     std::string_view source,
                                     typedtree::FileKind kind,
                                     PropertyAccess access,
                                     EffectPlace place,
                                     Imports const& imports,
                                     Diagnostics& diagnostics) const;

    /// Finds out the effects of a file and compares them with what it declares.
    /// @param file The file, which has no errors. Gets its effects, unless a module with errors has none.
    void examineEffects(TypedFile& file,
                        EffectPlace place,
                        Imports const& imports,
                        Diagnostics& diagnostics) const;

    /// Fills in the result for a file: what waits for a proof, and the tree or the reason why there is none.
    /// @param result Has the names, the diagnostics and the faulty modules.
    void complete(CheckResult& result, TypedFile const& file, ModuleExports const& imported) const;

    /// Checks a module, unless that has been done.
    /// @param module The module. Gets all its diagnostics, and keeps its syntax tree.
    /// @param modules Those in front of it.
    /// @param results See examineWith().
    [[nodiscard]] ProgramModule checkModule(ImportedModule& module,
                                            std::vector<ProgramModule> const& modules,
                                            std::vector<CheckResult>* results);

    /// Forgets a module that had another text, and all that was checked with it.
    /// @param path The canonical path of the module.
    /// @param source Its text now.
    void forgetOldTexts(std::filesystem::path const& path, std::string_view source);

    /// Takes interfaces apart, the last one first. An interface owns those that it refers to, and a chain of
    /// imports can be longer than the calls of destructors that fit on the stack.
    /// @param interfaces Each one is behind those that it refers to.
    static void release(std::vector<Interface> interfaces);

    Catalogue const& _catalogue;
    ModuleSource& _modules;
    EffectChecks _effects;
    std::map<std::filesystem::path, std::vector<KnownModule>> _known; ///< By the canonical path.
    /// The interfaces of all known modules, each behind those that it refers to. The destructor needs this.
    std::vector<Interface> _interfaces;
    std::size_t _checkedModules = 0;
};

} // namespace endo::frontend
