// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <filesystem>
#include <memory>
#include <vector>

#include <frontend/Analysis.hpp>
#include <frontend/check/Checker.hpp>

namespace endo::frontend
{

/// A checked file with what it imports.
struct AnalysedFile
{
    std::filesystem::path path; ///< Its path as it was given.
    ExaminedFile examined;      ///< What the checker knows about it.
    /// What each module of the program offers, in the order of ImportGraph::modules. Null for one that cannot
    /// be read.
    std::vector<std::shared_ptr<ModuleInterface const>> interfaces;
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
