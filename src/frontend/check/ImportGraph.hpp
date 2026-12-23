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
    /// imports as `Text` is `Tools.Text`.
    std::string name;
    std::filesystem::path path; ///< The file, as ModuleSource::canonical() gives it.
    std::string source;         ///< Its text.
    syntax::File file;          ///< What the parser made of it.
    Diagnostics diagnostics;    ///< The errors in it, those of the parser and of its imports.
    ModuleImports imports;      ///< What it imports itself.
};

/// All modules that a program needs.
struct ImportGraph
{
    /// The modules in the order in which they initialise: each one behind those that it imports, otherwise in
    /// the order of the import lines. A module is there once, however often it is imported.
    std::vector<ImportedModule> modules;
    ModuleImports imports; ///< What the file itself imports.
};

/// Loads and parses the modules that a file imports, and those that they import.
/// @param file The file. Its imports at the top level and in inline modules count, not those in functions.
/// @param path Its path.
/// @param source Finds the modules.
/// @param diagnostics Receives the errors for the import lines of the file; those of a module are in
///                    ImportedModule::diagnostics.
/// @return The modules that could be loaded.
[[nodiscard]] ImportGraph loadImports(syntax::File const& file,
                                      std::filesystem::path const& path,
                                      ModuleSource& source,
                                      Diagnostics& diagnostics);

} // namespace endo::frontend
