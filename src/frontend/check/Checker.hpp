// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/ImportGraph.hpp>
#include <frontend/check/Inference.hpp>
#include <frontend/check/Modules.hpp>
#include <frontend/check/NotChecked.hpp>
#include <frontend/syntax/Syntax.hpp>
#include <typedtree/Tree.hpp>

namespace endo::frontend
{

/// Whether a Checker has given a result for a file before.
enum class Reported : uint8_t
{
    First, ///< No, this is the first one for this text of the file.
    Again, ///< Yes. Who counts files or places over several calls leaves this one out.
};

/// What came out for one file.
struct CheckResult
{
    std::string file; ///< Its name: as it was given, or the whole path of a module.
    /// The name by which the trees of the program refer to it, see ImportedModule::name; empty for the file
    /// that was asked for.
    std::string module;
    std::string source; ///< Its text, for formatDiagnostic().
    /// Its tree. Absent if the file or a module that it needs has an error, and if the file uses something
    /// that is not supported yet: then `notChecked` has an entry that says what.
    std::optional<typedtree::Tree> tree;
    /// What was found in it. For a module that is reported again, only what was not reported before.
    std::vector<Diagnostic> diagnostics;
    std::vector<NotChecked> notChecked;       ///< What nothing checks yet, in the order of the places.
    std::vector<SourceRange> manualResources; ///< Every `let manual`.
    /// The names of the modules with errors that it needs, directly or not, in alphabetical order. Their
    /// errors are in the results for them, in this call or an earlier one.
    std::vector<std::string> faultyModules;
    Reported reported {}; ///< Whether there was a result for the file before.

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
    /// The names of the modules with errors, see CheckResult::faultyModules. An error that only the lowering
    /// finds counts if check() has found it before.
    std::vector<std::string> faultyModules;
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
    /// can
    ///                change in between.
    Checker(Catalogue const& catalogue, ModuleSource& modules);
    ~Checker();
    Checker(Checker const&) = delete;
    Checker(Checker&&) = delete;
    Checker& operator=(Checker const&) = delete;
    Checker& operator=(Checker&&) = delete;

    /// Checks a file and the modules that it needs.
    /// @param source The text of the file.
    /// @param path Its path as the user gave it. An empty one stands for the prompt.
    /// @return The result for the file, followed by those for the modules that it needs, in the order in
    /// which
    ///         they initialise. A module that was reported before, by this or another call, is left out
    ///         unless it has an error that is new: a circular import, for example, depends on the program. So
    ///         who needs the trees of all modules of a program uses a new Checker for it.
    [[nodiscard]] std::vector<CheckResult> check(std::string source, std::filesystem::path const& path);

    /// Does the same up to the rules, without lowering, for tools that show what is known about a file. It
    /// reports nothing: what check() returns later is the same as without this call.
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
        std::string name;                   ///< Its name in the program.
        std::string source;                 ///< Its text.
        std::vector<std::string> notLoaded; ///< See ImportedModule::notLoaded.
        std::vector<Diagnostic>
            loading; ///< What was reported while it was loaded, such as a circular import.
        std::vector<ModuleInterface const*> needs;        ///< See Imports::needs.
        std::shared_ptr<ModuleInterface const> interface; ///< See ProgramModule::interface.
        Readable readable {};                             ///< Whether its text can be read.
        /// Everything that was found before the lowering.
        Diagnostics diagnostics;
        bool isFaulty {};   ///< Whether it has errors itself.
        bool isReported {}; ///< Whether check() has seen it. Otherwise nobody has looked at its tree.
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

    /// What check() has reported for the latest text of a file.
    struct Report
    {
        std::string source; ///< The text.
        /// The places. The messages do not count: the names of types in them can differ.
        std::set<std::pair<Severity, SourceRange>> places;
    };

    /// @param names The imports of a file, as in ImportGraph.
    /// @param modules The modules of the program so far.
    [[nodiscard]] static Imports importsOf(ModuleImports const& names,
                                           std::vector<ProgramModule> const& modules);

    /// Gets a module after it was checked, with its diagnostics but without its syntax tree, which is in the
    /// TypedFile. Returns whether it has errors.
    using ModuleVisitor = std::function<bool(ImportedModule const&, TypedFile const&, Imports const&)>;

    /// Checks a file and the modules that it needs, without lowering.
    /// @param visit Called for each module that check() has not seen; empty for examine().
    [[nodiscard]] ExaminedFile examineWith(std::string source,
                                           std::filesystem::path const& path,
                                           ModuleVisitor const& visit);

    /// Runs the steps between the loading of the imports and the lowering.
    /// @param file The file.
    /// @param source Its text.
    /// @param kind What kind of file it is.
    /// @param imported What it imports.
    /// @param diagnostics Receives the errors. If the text is no UTF-8, that is the only one in the end.
    /// @return The file with its types.
    [[nodiscard]] TypedFile runSteps(syntax::File file,
                                     std::string_view source,
                                     typedtree::FileKind kind,
                                     ModuleExports const& imported,
                                     Diagnostics& diagnostics) const;

    /// Fills in the result for a file: what is not checked, and the tree or the reason why there is none.
    /// @param result Has the names, the diagnostics and the faulty modules.
    void complete(CheckResult& result, TypedFile const& file, ModuleExports const& imported) const;

    /// Checks a module, unless that has been done.
    /// @param module The module. Gets all its diagnostics, and keeps its syntax tree.
    /// @param modules Those in front of it.
    /// @param visit See examineWith().
    [[nodiscard]] ProgramModule checkModule(ImportedModule& module,
                                            std::vector<ProgramModule> const& modules,
                                            ModuleVisitor const& visit);

    /// Forgets a module that had another text, or that could load other imports, and all that was checked
    /// with it. The places that were reported for these are forgotten too: an error there would be another
    /// one.
    /// @param latest The module as it is now.
    void forgetOutdated(ImportedModule const& latest);

    /// Takes interfaces apart, the last one first. An interface owns those that it refers to, and a chain of
    /// imports can be longer than the calls of destructors that fit on the stack.
    /// @param interfaces Each one is behind those that it refers to.
    static void release(std::vector<Interface> interfaces);

    /// Remembers that a result is reported, and sets CheckResult::reported.
    /// @param path The canonical path of the file; empty for the prompt, which is always new.
    /// @return The diagnostics at places that were not reported before.
    [[nodiscard]] std::vector<Diagnostic> remember(std::filesystem::path path, CheckResult& result);

    Catalogue const& _catalogue;
    ModuleSource& _modules;
    std::map<std::filesystem::path, std::vector<KnownModule>> _known; ///< By the canonical path.
    std::map<std::filesystem::path, Report> _reports;                 ///< By the canonical path.
    /// The interfaces of all known modules, each behind those that it refers to. The destructor needs this.
    std::vector<Interface> _interfaces;
    std::size_t _checkedModules = 0;
};

} // namespace endo::frontend
