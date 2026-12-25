// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string>
#include <vector>

#include <codegen/CompiledModule.hpp>
#include <frontend/Diagnostic.hpp>

/// The compiler of the playground: from the text of a program to the modules that the browser runs.
namespace endo::playground
{

/// What became of a program.
struct Compilation
{
    /// The modules in the order in which they run: those of the library that the program uses, then itself.
    /// Empty if the program has a mistake.
    std::vector<codegen::CompiledModule> modules;
    std::vector<frontend::Diagnostic> diagnostics; ///< Mistakes, warnings, and what is not supported yet.
};

/// Checks and compiles a program of one file. It can use the library, but import no files.
/// @param source Its text.
/// @param file Its name, for messages.
/// @return Its modules, or what is wrong with it.
[[nodiscard]] Compilation compile(std::string source, std::string const& file);

} // namespace endo::playground
