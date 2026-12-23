// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <span>
#include <string>
#include <string_view>

/// @file EngineCommand.hpp
/// What the program endo does with the option --engine=isoline. It is there only if endo is built with
/// ENDO_ISOLINE_SHELL.

namespace endo
{
class TTY;
}

namespace endo::engine
{

/// Compiles and runs a file: the hidden command `endo --engine=isoline FILE ARGUMENTS`.
///
/// A file whose name ends with `.tree` has a typed tree in its text form (typedtree/Text.hpp); every other
/// one has source in the strict language.
///
/// The program prints to standard output and standard error. If a check fails, or if the file cannot be read,
/// compiled or run, standard error says why.
/// @param path The file.
/// @param arguments What the program sees as `args`.
/// @return The exit code: 0 if the program ran to its end, its own if it ended itself, 130 after Ctrl-C, 141
///         if it was stopped because nobody reads its output any more, and
///         1 in every other case.
[[nodiscard]] int runFile(std::string_view path, std::span<char const* const> arguments);

/// The same on another terminal, for tests. What the engine itself has to say still goes to the standard
/// error of the process.
/// @param tty Where all output goes.
/// @param path As above.
/// @param arguments As above.
/// @return As above.
[[nodiscard]] int runFile(TTY& tty, std::string_view path, std::span<char const* const> arguments);

/// Reads lines from standard input and runs each as if it was typed at the prompt: the hidden command
/// `endo --engine=isoline --lines`. A line that is incomplete goes on in the next one. There is no prompt,
/// and no init.endo or directory config is read.
/// @return The code that `exit` was called with, or else `$?` after the last line.
[[nodiscard]] int runLines();

/// The same on another terminal, for tests.
/// @param tty Where the lines come from, and where all output goes.
/// @return As runLines().
[[nodiscard]] int runLines(TTY& tty);

/// How strict programs run on this machine, found by starting a session as a program would: a line of
/// `endo --version`, such as `Engine: Isoline 29830117c9a4, compiled`. Where the machine refuses to compile,
/// the line ends with `interpreted: <why>`; where nothing can run, with `unavailable: <why>`.
/// @return The line, without a line end.
[[nodiscard]] std::string describeEngine();

} // namespace endo::engine
