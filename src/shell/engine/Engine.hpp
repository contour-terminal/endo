// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <span>
#include <string_view>

/// @file Engine.hpp
/// Runs typed trees on Isoline. Nothing else in src/shell knows of src/codegen and src/runtime; both are in
/// endo only if it is built with ENDO_ISOLINE_SHELL.

namespace endo::engine
{

/// Compiles and runs a typed tree: the hidden command `endo --engine=isoline FILE.tree ARGUMENTS`.
///
/// The program prints to standard output and standard error. If a check fails, or if the file cannot be read,
/// compiled or run, standard error says why.
/// @param path The file, which holds the text form of the tree (typedtree/Text.hpp).
/// @param arguments What the program sees as `args`.
/// @return The exit code: 0 if the program ran to its end, its own if it ended itself, 130 after Ctrl-C, 141
/// if
///         it was stopped because nobody reads its output any more, and
///         1 in every other case.
[[nodiscard]] int runTreeFile(std::string_view path, std::span<char const* const> arguments);

} // namespace endo::engine
