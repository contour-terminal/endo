// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/check/Modules.hpp>
#include <frontend/syntax/Syntax.hpp>

namespace endo::frontend
{

/// What a file imports: from the name in that file to the index in ImportGraph::modules. A failed import is
/// not there; it has been reported.
using ModuleImports = std::map<std::string, std::size_t, std::less<>>;

/// A module that a program imports, directly or not.
struct ImportedModule
{
    /// Its name in the whole program; no two modules have the same. A module next to `Tools.A` that this
    /// imports as `Text` is `Tools.Text`. If a link leads to a module whose name is taken, it gets one that
    /// no import can have, such as `./Text`.
    std::string name;
    std::filesystem::path path; ///< The file, as ModuleSource::canonical() gives it.
    std::string source;         ///< Its text.
    syntax::File file;          ///< What the parser made of it.
    Diagnostics diagnostics;    ///< The errors in it, those of the parser and of its imports.
    ModuleImports imports;      ///< What it imports itself.
    /// The names in its import lines for which no file could be loaded. Other imports fail because of the
    /// program, as a circular one.
    std::vector<std::string> notLoaded;
};

/// All modules that a program needs.
struct ImportGraph
{
    /// The modules in the order in which they initialise: each one behind those that it imports, otherwise in
    /// the order of the import lines. A module is there once, however often it is imported.
    std::vector<ImportedModule> modules;
    ModuleImports imports; ///< What the file itself imports.
    /// The module of the file's own types. A script or session file has none, so it is empty. That of a
    /// module is the name of the file, or `./` and that if the program has another module with this name.
    std::string name;
};

/// Loads and parses the modules that a file imports, and those that they import.
///
/// A module is loaded once, by the first import that reaches it. If several links lead to it, and a module
/// that it imports is next to one of the links but not next to the real file, only the first link counts: the
/// import can then fail or find another file, depending on the order of the import lines.
/// @param file The file. Its imports at the top level and in inline modules count, not those in functions.
/// @param path Its path as the user gave it, with links. An empty one stands for the prompt.
/// @param source Finds the modules.
/// @param diagnostics Receives the errors for the import lines of the file; those of a module are in
///                    ImportedModule::diagnostics.
/// @return The modules that could be loaded.
[[nodiscard]] ImportGraph loadImports(syntax::File const& file,
                                      std::filesystem::path const& path,
                                      ModuleSource& source,
                                      Diagnostics& diagnostics);

} // namespace endo::frontend
