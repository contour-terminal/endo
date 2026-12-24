// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <expected>
#include <span>
#include <string>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/catalogue/LibraryFile.hpp>
#include <frontend/check/Inference.hpp>

/// The built-in functions that are written in Endo.
namespace endo::frontend
{

/// A library file that is written in Endo, with its types.
struct CheckedLibraryFile
{
    std::string name; ///< Its name without folders, as in `Seq.endo`.
    TypedFile file;   ///< The file. What it uses of the files in front of it is a BuiltinRef.
};

/// The built-in functions, with what follows from the bodies of those that are written in Endo.
struct CheckedLibrary
{
    /// The functions, with the limits that their bodies need, such as `'a: ordered` for `sort`.
    Catalogue catalogue;
    std::vector<CheckedLibraryFile> files; ///< The files with bodies, in the given order.
    FunctionLimits limits; ///< Those of all functions that are written in Endo and not private.
};

/// Checks library files.
/// @param files The files, see Catalogue::load(). One that is written in Endo can use those in front of it
///              and its own functions, but not those behind it.
/// @param properties The properties of the shell, see Catalogue::load(). The files cannot use them.
/// @return The library, or all errors of the first file that has any.
[[nodiscard]] std::expected<CheckedLibrary, std::vector<Diagnostic>> checkLibrary(
    std::span<LibraryFile const> files, std::span<ShellProperty const> properties = {});

/// Compares what the functions of a library do with the `uses` in their heads. That is a matter of tests and
/// of the build: who uses a library believes the heads.
/// @param library The library.
/// @return What is wrong.
[[nodiscard]] std::vector<Diagnostic> checkLibraryEffects(CheckedLibrary const& library);

/// @return The library that is part of the program.
[[nodiscard]] CheckedLibrary const& builtInLibrary();

} // namespace endo::frontend
