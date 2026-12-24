// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <map>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/EffectRules.hpp>
#include <frontend/check/ImportGraph.hpp>
#include <frontend/check/Modules.hpp>
#include <frontend/prompt/PromptTypes.hpp>
#include <frontend/syntax/Syntax.hpp>
#include <typedtree/Tree.hpp>

namespace core::platform
{
class FileSystem;
}

namespace endo::frontend
{

/// Where a file is imported from.
enum class ImportOrigin : uint8_t
{
    Typed, ///< A typed line: the module folders first, then the working directory.
    File,  ///< A session file: its own folder first.
};

/// What was read for the imports of a file. With it, they can be loaded again without reading anything.
struct ReadImports
{
    /// What each import line has found, by the importing file, as it was found, and the name.
    std::map<std::pair<std::filesystem::path, std::string>, std::expected<LoadedModule, ImportError>> modules;
    std::map<std::filesystem::path, std::filesystem::path> canonical; ///< The canonical paths.
};

/// The modules of a program that goes on, such as the prompt: each file is read once and keeps its name.
///
/// A module counts from the moment when giveOut() gives out its tree. From then on its file is not read
/// again, whatever changes in it, so no two states of a file are mixed. Can be copied to try something out.
class SessionModules
{
  public:
    /// @param catalogue The built-in functions and types; must outlive this object and its copies.
    /// @param files Where the modules are read from; must outlive this object and its copies.
    /// @param folders The folders for modules that every line can use, in this order. They need not exist.
    /// @param effects Whether effects and endings are checked.
    SessionModules(Catalogue const& catalogue,
                   core::platform::FileSystem const& files,
                   std::vector<std::filesystem::path> folders,
                   EffectChecks effects);

    /// Which module another one imports.
    struct Need
    {
        std::filesystem::path path;  ///< Its canonical path.
        std::string name;            ///< Its name in the whole program.
        ModulePlace place {};        ///< Where it was found.
        std::string writtenName;     ///< The name in the import line.
        std::filesystem::path found; ///< The path under which it was found.
        auto operator<=>(Need const&) const = default;
    };

    /// What others know about a module.
    struct Module
    {
        std::string name;                                 ///< Its name in the whole program.
        std::filesystem::path path;                       ///< Its canonical path.
        std::string source;                               ///< Its text.
        std::shared_ptr<ModuleInterface const> interface; ///< What it offers. Never null.
        std::vector<Need> needs;                          ///< The modules that it imports.
        bool canChangeNames = false; ///< Whether it has a function that can change the names in scope.
    };

    /// A module that was read just now, with its tree.
    struct NewModule
    {
        Module module;
        typedtree::Tree tree;
    };

    /// What a file imports.
    struct Loaded
    {
        ModuleExports imported; ///< The modules, by the names in the import lines. Also those with errors.
        /// The modules that it needs, directly or not, sorted by path, with the texts that are used. Without
        /// those that an import found through the module folders, and without the neighbours of these. But
        /// all that lies at or below the folder of the file belongs here, however it was found. If the file
        /// is in a folder that lies in a module folder, that whole folder counts.
        std::vector<NeededFile> files;
        std::vector<NeededImport> imports;   ///< Which of these the file imports itself.
        ReadImports read;                    ///< What was read for this.
        std::vector<Diagnostic> diagnostics; ///< What is wrong in the import lines and in the modules.
        std::vector<Diagnostic> notices;     ///< Where a module was found; that a file is different now.
        /// The modules that giveOut() has to give out, dependencies first; none after an error.
        std::vector<NewModule> newModules;
        /// Those of `imported` that can change the names in scope, by their names in the whole program.
        std::set<std::string, std::less<>> nameChangers;
    };

    /// Loads and checks what a file imports. Of the modules that were not given out, nothing is kept.
    ///
    /// Each diagnostic is about the import line that leads to the module, since only the text of the file
    /// itself is known to whoever shows it. The place in the module is a part of the message.
    /// @param file The file.
    /// @param place For Typed the working directory; for File the path of the file.
    /// @param origin What the file is.
    /// @param read If given, what an earlier call has read. Then this one does not look at the files, and a
    ///             module that is not among it is missing.
    [[nodiscard]] Loaded load(syntax::File const& file,
                              std::filesystem::path const& place,
                              ImportOrigin origin,
                              ReadImports const* read = nullptr);

    /// @return The one path by which a file is told apart from others.
    [[nodiscard]] std::filesystem::path canonical(std::filesystem::path const& path) const;

    /// Gives out the trees that a part needs and that were not given out before, dependencies first. From now
    /// on, these modules are kept as they are.
    /// @param loaded What load() gave, without errors, and with no other call in between.
    [[nodiscard]] std::vector<typedtree::Tree> giveOut(Loaded loaded);

    /// The trees could not be run. The next import reads the modules again. As long as nothing in them has
    /// changed, they get the same names, so that one which did run is not run twice. Otherwise they get new
    /// ones, since whoever runs them can know the old ones already.
    /// @param modules The names of the modules, all from one call of giveOut().
    void forget(std::span<std::string const> modules);

    /// @param name The name of a module in the whole program, or its file as messages show it.
    /// @return The module as it was given out last, also if it could not be run; else null.
    [[nodiscard]] Module const* find(std::string_view name) const;

    /// Takes over which notices a copy of this object has given, so that they are not given again.
    void noteShown(SessionModules const& copy) { _shown = copy._shown; }

  private:
    using ByPath = std::map<std::filesystem::path, Module>;

    /// The notices that were given, each only once for a file.
    struct Shown
    {
        std::set<std::filesystem::path> places;  ///< Where a module was found.
        std::set<std::filesystem::path> changes; ///< That a file is different now.
    };

    [[nodiscard]] EarlierModules earlier(ReadImports const* read) const;
    [[nodiscard]] bool isAsBefore(Module const& former, ReadImports const* read) const;
    [[nodiscard]] bool dropOtherImports(ImportGraph const& graph, std::span<std::vector<Need> const> needs);
    void noteChanges(ImportedModule const& module,
                     std::string const& file,
                     SourceRange const& line,
                     Loaded& loaded);
    void addFiles(std::vector<Need> const& needs,
                  std::span<Module const> modules,
                  std::span<std::filesystem::path const> project,
                  Loaded& loaded) const;

    Catalogue const* _catalogue;
    core::platform::FileSystem const* _files;
    std::vector<std::filesystem::path> _folders;
    EffectChecks _effects;
    ByPath _kept;                              ///< Those that were given out.
    ByPath _former;                            ///< Those that could not be run.
    std::set<std::string, std::less<>> _names; ///< All names that were given out.
    Shown _shown;
};

} // namespace endo::frontend
