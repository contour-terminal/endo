// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file Commands.hpp
/// @brief The functions behind the rows of Table.cpp. Each is a @ref endo::commands::Command.

#include <span>
#include <string>

#include <commands/CommandWord.hpp>
#include <commands/Context.hpp>

namespace endo::commands
{

// Cat.cpp

/// `cat`: concatenates files, and on a terminal highlights or renders them.
[[nodiscard]] int runCat(Context& context, std::span<CommandWord const> arguments);

// Files.cpp

/// `cp`: copies files and directories.
[[nodiscard]] int runCp(Context& context, std::span<CommandWord const> arguments);
/// `ln`: creates links.
[[nodiscard]] int runLn(Context& context, std::span<CommandWord const> arguments);
/// `mkdir`: creates directories.
[[nodiscard]] int runMkdir(Context& context, std::span<CommandWord const> arguments);
/// `mktemp`: creates a file or directory with a new name.
[[nodiscard]] int runMktemp(Context& context, std::span<CommandWord const> arguments);
/// `mv`: moves files and directories.
[[nodiscard]] int runMv(Context& context, std::span<CommandWord const> arguments);
/// `realpath`: resolves links in paths.
[[nodiscard]] int runRealpath(Context& context, std::span<CommandWord const> arguments);
/// `rm`: removes files and directories.
[[nodiscard]] int runRm(Context& context, std::span<CommandWord const> arguments);
/// `touch`: creates files or sets their time to now.
[[nodiscard]] int runTouch(Context& context, std::span<CommandWord const> arguments);

// Find.cpp

/// `find`: searches directories for files.
[[nodiscard]] int runFind(Context& context, std::span<CommandWord const> arguments);
/// Whether `find` refuses these words, which come without its name.
[[nodiscard]] bool refusesFind(std::span<CommandWord const> words);

// Grep.cpp

/// `grep`: searches files for text.
[[nodiscard]] int runGrep(Context& context, std::span<CommandWord const> arguments);
/// Whether `grep` refuses these words, which come without its name.
[[nodiscard]] bool refusesGrep(std::span<CommandWord const> words);

// Processes.cpp

/// `kill`: sends signals to processes and jobs.
[[nodiscard]] int runKill(Context& context, std::span<CommandWord const> arguments);
/// `pgrep`: finds processes by a pattern.
[[nodiscard]] int runPgrep(Context& context, std::span<CommandWord const> arguments);
/// `pidof`: finds processes by name.
[[nodiscard]] int runPidof(Context& context, std::span<CommandWord const> arguments);
/// `pkill`: sends signals to processes found by a pattern.
[[nodiscard]] int runPkill(Context& context, std::span<CommandWord const> arguments);
/// `timeout`: runs a program for a limited time.
[[nodiscard]] int runTimeout(Context& context, std::span<CommandWord const> arguments);

// System.cpp

/// `cal`: shows a calendar.
[[nodiscard]] int runCal(Context& context, std::span<CommandWord const> arguments);
/// `clip`: copies its input or arguments to the clipboard.
[[nodiscard]] int runClip(Context& context, std::span<CommandWord const> arguments);
/// `date`: shows the time.
[[nodiscard]] int runDate(Context& context, std::span<CommandWord const> arguments);
/// `hostname`: shows the computer's name.
[[nodiscard]] int runHostname(Context& context, std::span<CommandWord const> arguments);
/// `nproc`: shows how many processors there are.
[[nodiscard]] int runNproc(Context& context, std::span<CommandWord const> arguments);
/// `pwd`: shows the working directory.
[[nodiscard]] int runPwd(Context& context, std::span<CommandWord const> arguments);
/// `sleep`: waits.
[[nodiscard]] int runSleep(Context& context, std::span<CommandWord const> arguments);
/// `uname`: shows what system this is.
[[nodiscard]] int runUname(Context& context, std::span<CommandWord const> arguments);
/// `whoami`: shows the user's name.
[[nodiscard]] int runWhoami(Context& context, std::span<CommandWord const> arguments);

// Script.cpp

/// `cd`: changes the working directory of the process.
[[nodiscard]] int runCd(Context& context, std::span<CommandWord const> arguments);
/// `ls`: lists the names in directories.
[[nodiscard]] int runLs(Context& context, std::span<CommandWord const> arguments);
/// `ps`: lists processes.
[[nodiscard]] int runPs(Context& context, std::span<CommandWord const> arguments);
/// `read`: passes on one line.
[[nodiscard]] int runRead(Context& context, std::span<CommandWord const> arguments);
/// `which`: finds programs.
[[nodiscard]] int runWhich(Context& context, std::span<CommandWord const> arguments);

// Text.cpp

/// `basename`: strips directory and suffix from a path.
[[nodiscard]] int runBasename(Context& context, std::span<CommandWord const> arguments);
/// `cut`: extracts fields or characters from lines.
[[nodiscard]] int runCut(Context& context, std::span<CommandWord const> arguments);
/// `dirname`: strips the last component from a path.
[[nodiscard]] int runDirname(Context& context, std::span<CommandWord const> arguments);
/// `echo`: writes its arguments.
[[nodiscard]] int runEcho(Context& context, std::span<CommandWord const> arguments);
/// `head`: outputs the first lines.
[[nodiscard]] int runHead(Context& context, std::span<CommandWord const> arguments);
/// `sort`: sorts lines.
[[nodiscard]] int runSort(Context& context, std::span<CommandWord const> arguments);
/// `tail`: outputs the last lines, and follows a growing file.
[[nodiscard]] int runTail(Context& context, std::span<CommandWord const> arguments);
/// `tee`: copies the input to the output and to files.
[[nodiscard]] int runTee(Context& context, std::span<CommandWord const> arguments);
/// `tr`: translates or deletes characters.
[[nodiscard]] int runTr(Context& context, std::span<CommandWord const> arguments);
/// `uniq`: filters adjacent duplicate lines.
[[nodiscard]] int runUniq(Context& context, std::span<CommandWord const> arguments);
/// `wc`: counts lines, words and characters.
[[nodiscard]] int runWc(Context& context, std::span<CommandWord const> arguments);

} // namespace endo::commands
