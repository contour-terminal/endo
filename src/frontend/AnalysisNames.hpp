// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <filesystem>
#include <memory>
#include <vector>

#include <frontend/Analysis.hpp>

namespace endo::frontend
{

/// A checked file with what it imports.
struct AnalysedFile
{
    std::filesystem::path path;                                     ///< Its path as it was given.
    TypedFile typed;                                                ///< The file.
    ImportGraph modules;                                            ///< The modules that it needs.
    std::vector<std::shared_ptr<ModuleInterface const>> interfaces; ///< What each of these offers.
    ModuleExports imported; ///< The interfaces of those that it imports itself, by their names in it.
};

/// The names in a file and what they stand for.
struct AnalysedNames
{
    std::vector<Symbol> symbols; ///< See Analysis::symbols().
    std::vector<NameAt> names;   ///< See Analysis::names(). They point to the symbols.
};

/// Finds all names in a file.
/// @param file The file.
/// @param catalogue The built-in functions and types.
/// @return The names of which something is known.
[[nodiscard]] AnalysedNames namesIn(AnalysedFile const& file, Catalogue const& catalogue);

} // namespace endo::frontend
