// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <frontend/Analysis.hpp>
#include <ide/Occurrences.hpp>

/// Which functions use which others.
namespace endo::ide
{

/// Something that is called, or that calls.
struct CallItem
{
    std::string name;                 ///< Its name; empty for the statements at the top level of a file.
    frontend::SymbolKind kind {};     ///< What it is; Module for a file.
    frontend::DefinitionPlace place;  ///< Its name in its file.
    frontend::SourceRange definition; ///< The whole definition.
};

/// One end of some calls.
struct CallLink
{
    CallItem item;                            ///< The function at the other end.
    std::vector<frontend::SourceRange> calls; ///< Where it is mentioned, in the file of the caller.
};

/// @param analysis A source.
/// @param position A place in it.
/// @return The function or property that the name at the place stands for. Nothing if it is something else,
/// or
///         built in.
[[nodiscard]] std::optional<CallItem> callItemAt(frontend::Analysis const& analysis,
                                                 frontend::SourcePosition position);

/// @param files The files to look in.
/// @param item A function.
/// @param modules Knows which paths lead to the same file.
/// @return Who uses it, also as a value. A use inside of several functions counts for the innermost one with
///         a name.
[[nodiscard]] std::vector<CallLink> callersOf(std::span<ProjectFile const> files,
                                              CallItem const& item,
                                              frontend::ModuleSource const& modules);

/// @param analysis The file that defines a function.
/// @param item The function.
/// @return The functions that it uses, without those that are built in.
[[nodiscard]] std::vector<CallLink> calleesOf(frontend::Analysis const& analysis, CallItem const& item);

} // namespace endo::ide
