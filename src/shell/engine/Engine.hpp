// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string_view>

/// @file Engine.hpp
/// Runs strict programs on Isoline. Nothing else in src/shell knows of src/program, src/codegen and
/// src/runtime; these are in endo only if it is built with ENDO_ISOLINE_SHELL.

namespace endo::engine
{

/// Compiles and runs a file: the hidden command `endo --engine=isoline FILE`.
///
/// A file whose name ends with `.tree` has a typed tree in its text form (typedtree/Text.hpp); every other
/// one has source in the strict language.
///
/// The program prints to standard output and standard error. If a check fails, or if the file cannot be read,
/// compiled or run, standard error says why.
/// @param path The file.
/// @return The exit code: 0 if the program ran to its end, its own if it ended itself, 130 after Ctrl-C, and
///         1 in every other case.
[[nodiscard]] int runFile(std::string_view path);

} // namespace endo::engine
