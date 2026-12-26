// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include <codegen/Compiler.hpp>
#include <proving/Proving.hpp>

/// @file EngineCommand.hpp
/// What the program endo does with a file.

namespace endo
{
class TTY;
}

namespace endo::engine
{

using proving::ProofChoice;
using proving::ProofDemand;
using proving::ProvenChecks;

using codegen::ValueMemory;

/// Where scripts and the prompt keep their values unless endo is asked for something else.
constexpr auto DefaultMemory = ValueMemory::Counted;

/// Compiles and runs a file: `endo FILE ARGUMENTS`.
///
/// A file whose name ends with `.tree` has a typed tree in its text form (typedtree/Text.hpp); every other
/// one has source in the strict language.
///
/// The program prints to standard output and standard error. If a check fails, or if the file cannot be read,
/// compiled or run, standard error says why.
/// @param path The file.
/// @param arguments What the program sees as `args`.
/// @param moduleFolders The folders where imports are looked for after that of the file.
/// @param proofs What has to be proven before the program starts, and what becomes of the proven checks. If
///               something is not proven, it does not start. In a typed tree nothing is, so all checks stay.
/// @param memory Where the values are kept. If they are to be counted, a program still keeps them as before
/// if it needs
///               something that counted ones cannot do yet, and so does a typed tree.
/// @return The exit code: 0 if the program ran to its end, its own if it ended itself, 130 after Ctrl-C, 141
///         if it was stopped because nobody reads its output any more, and
///         1 in every other case.
[[nodiscard]] int runFile(std::string_view path,
                          std::vector<std::string> const& arguments,
                          std::vector<std::filesystem::path> const& moduleFolders,
                          ProofChoice proofs = {},
                          ValueMemory memory = DefaultMemory);

/// The same on another terminal, for tests. What the engine itself has to say still goes to the standard
/// error of the process.
/// @param tty Where all output goes.
/// @param path As above.
/// @param arguments As above.
/// @param moduleFolders As above.
/// @param proofs As above.
/// @param memory As above.
/// @return As above.
[[nodiscard]] int runFile(TTY& tty,
                          std::string_view path,
                          std::vector<std::string> const& arguments,
                          std::vector<std::filesystem::path> const& moduleFolders = {},
                          ProofChoice proofs = {},
                          ValueMemory memory = DefaultMemory);

/// Runs all that comes from standard input as one script in the strict language: `endo < FILE`. If it has a
/// mistake, one more line names `endo -c`, since many expect lines as at the prompt here.
/// @param arguments What the program sees as `args`.
/// @param moduleFolders The folders where imports are looked for after the working directory.
/// @param proofs As for runFile().
/// @param memory As for runFile().
/// @return As runFile().
[[nodiscard]] int runInput(std::vector<std::string> const& arguments,
                           std::vector<std::filesystem::path> const& moduleFolders,
                           ProofChoice proofs = {},
                           ValueMemory memory = DefaultMemory);

/// Reads lines from standard input and runs each as if it was typed at the prompt: the hidden command
/// `endo --lines`. A line that is incomplete goes on in the next one, and an
/// indented block waits for the line behind it, see frontend::PromptFeed. There is no prompt, and no
/// init.endo or directory config is read.
/// @param moduleFolders The folders where imports are looked for after the working directory.
/// @return The code that `exit` was called with, or else `$?` after the last line.
[[nodiscard]] int runLines(std::vector<std::filesystem::path> const& moduleFolders,
                           ValueMemory memory = DefaultMemory);

/// The same on another terminal, for tests.
/// @param tty Where the lines come from, and where all output goes.
/// @return As runLines().
[[nodiscard]] int runLines(TTY& tty,
                           std::vector<std::filesystem::path> const& moduleFolders = {},
                           ValueMemory memory = DefaultMemory);

/// How strict programs run on this machine, found by starting a session as a program would: a line of
/// `endo --version`, such as `Engine: Isoline 29830117c9a4, compiled`. Where the machine refuses to compile,
/// the line ends with `interpreted: <why>`; where nothing can run, with `unavailable: <why>`.
/// @return The line, without a line end.
[[nodiscard]] std::string describeEngine();

} // namespace endo::engine
