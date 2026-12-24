// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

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
/// @param moduleFolders The folders where imports are looked for after that of the file.
/// @return The exit code: 0 if the program ran to its end, its own if it ended itself, 130 after Ctrl-C, 141
///         if it was stopped because nobody reads its output any more, and
///         1 in every other case.
[[nodiscard]] int runFile(std::string_view path,
                          std::vector<std::string> const& arguments,
                          std::vector<std::filesystem::path> const& moduleFolders);

/// The same on another terminal, for tests. What the engine itself has to say still goes to the standard
/// error of the process.
/// @param tty Where all output goes.
/// @param path As above.
/// @param arguments As above.
/// @param moduleFolders As above.
/// @return As above.
[[nodiscard]] int runFile(TTY& tty,
                          std::string_view path,
                          std::vector<std::string> const& arguments,
                          std::vector<std::filesystem::path> const& moduleFolders = {});

/// Runs all that comes from standard input as one script in the strict language: `endo < FILE`. If it has a
/// mistake, one more line names `endo -c`, since many expect lines as at the prompt here.
/// @param arguments What the program sees as `args`.
/// @param moduleFolders The folders where imports are looked for after the working directory.
/// @return As runFile().
[[nodiscard]] int runInput(std::vector<std::string> const& arguments,
                           std::vector<std::filesystem::path> const& moduleFolders);

/// @param first Folders that the user has named, for example with `--module-path`.
/// @return Those, and then the user's own folder for modules.
[[nodiscard]] std::vector<std::filesystem::path> withUserModules(std::vector<std::filesystem::path> first);

/// Reads lines from standard input and runs each as if it was typed at the prompt: the hidden command
/// `endo --engine=isoline --lines`. A line that is incomplete goes on in the next one, and an
/// indented block waits for the line behind it, see frontend::PromptFeed. There is no prompt, and no
/// init.endo or directory config is read.
/// @param moduleFolders The folders where imports are looked for after the working directory.
/// @return The code that `exit` was called with, or else `$?` after the last line.
[[nodiscard]] int runLines(std::vector<std::filesystem::path> const& moduleFolders);

/// The same on another terminal, for tests.
/// @param tty Where the lines come from, and where all output goes.
/// @return As runLines().
[[nodiscard]] int runLines(TTY& tty, std::vector<std::filesystem::path> const& moduleFolders = {});

/// How strict programs run on this machine, found by starting a session as a program would: a line of
/// `endo --version`, such as `Engine: Isoline 29830117c9a4, compiled`. Where the machine refuses to compile,
/// the line ends with `interpreted: <why>`; where nothing can run, with `unavailable: <why>`.
/// @return The line, without a line end.
[[nodiscard]] std::string describeEngine();

} // namespace endo::engine
