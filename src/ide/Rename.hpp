// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <expected>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/Analysis.hpp>
#include <ide/Occurrences.hpp>

namespace endo::ide
{

/// A name that can get another one.
struct RenameTarget
{
    frontend::SourceRange range; ///< Where it stands: for `tryPort` only the `Port`.
    std::string name;            ///< The name.
};

/// Finds out whether the name at a place can be changed at all.
/// @param analysis A source.
/// @param position The place.
/// @return The name, or why it cannot be changed: it is built in, for example.
[[nodiscard]] std::expected<RenameTarget, std::string> renameTargetAt(frontend::Analysis const& analysis,
                                                                      frontend::SourcePosition position);

/// What a rename works on.
struct RenameScope
{
    /// Every file that can be changed and that has the old or the new name in its text.
    std::span<ProjectFile const> files;
    frontend::ModuleSource& modules;      ///< Finds the modules, with the present texts of all files.
    frontend::Catalogue const& catalogue; ///< The built-in functions.
    frontend::EffectChecks effects;       ///< Whether effects are checked.
};

/// The changes in one of several files.
struct FileEdits
{
    std::size_t file = 0;                  ///< The index of the file.
    std::vector<frontend::TextEdit> edits; ///< The changes, in the order of their places.
};

/// Gives something another name wherever it is mentioned.
///
/// The files are read again with the new name. If a name stands for something else then, or there is a new
/// mistake, nothing is changed.
/// @param scope The files.
/// @param file The index of the file with the name.
/// @param position The place of the name in it.
/// @param newName The new name.
/// @return The changes, or why there are none.
[[nodiscard]] std::expected<std::vector<FileEdits>, std::string> rename(RenameScope const& scope,
                                                                        std::size_t file,
                                                                        frontend::SourcePosition position,
                                                                        std::string_view newName);

} // namespace endo::ide
