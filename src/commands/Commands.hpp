// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file Commands.hpp
/// @brief The functions behind the rows of Table.cpp. Each is a @ref endo::commands::Command.

#include <span>
#include <string>

#include <commands/Context.hpp>

namespace endo::commands
{

// Cat.cpp

/// `cat`: concatenates files, and on a terminal highlights or renders them.
[[nodiscard]] int runCat(Context& context, std::span<std::string const> arguments);

// Text.cpp

/// `basename`: strips directory and suffix from a path.
[[nodiscard]] int runBasename(Context& context, std::span<std::string const> arguments);
/// `cut`: extracts fields or characters from lines.
[[nodiscard]] int runCut(Context& context, std::span<std::string const> arguments);
/// `dirname`: strips the last component from a path.
[[nodiscard]] int runDirname(Context& context, std::span<std::string const> arguments);
/// `echo`: writes its arguments.
[[nodiscard]] int runEcho(Context& context, std::span<std::string const> arguments);
/// `head`: outputs the first lines.
[[nodiscard]] int runHead(Context& context, std::span<std::string const> arguments);
/// `sort`: sorts lines.
[[nodiscard]] int runSort(Context& context, std::span<std::string const> arguments);
/// `tail`: outputs the last lines, and follows a growing file.
[[nodiscard]] int runTail(Context& context, std::span<std::string const> arguments);
/// `tee`: copies the input to the output and to files.
[[nodiscard]] int runTee(Context& context, std::span<std::string const> arguments);
/// `tr`: translates or deletes characters.
[[nodiscard]] int runTr(Context& context, std::span<std::string const> arguments);
/// `uniq`: filters adjacent duplicate lines.
[[nodiscard]] int runUniq(Context& context, std::span<std::string const> arguments);
/// `wc`: counts lines, words and characters.
[[nodiscard]] int runWc(Context& context, std::span<std::string const> arguments);

} // namespace endo::commands
