// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file BuiltinSpecs.hpp
/// @brief What completion knows of the built-in commands: it is made of the tables in src/commands.

#include <shell/completion/CommandSpec.hpp>

#include <vector>

#include <commands/Table.hpp>

namespace endo
{

/// @brief Tells completion what a command takes.
/// @param command The command.
/// @return Its options, to which `--help` is added, and what its arguments are.
[[nodiscard]] CommandSpec specOf(commands::CommandDescription const& command);

/// @brief Describes all built-in commands of a language.
/// @param language StrictLanguage, or Everywhere for the language of CoreVM, which has not all of them.
/// @return One entry for each command.
[[nodiscard]] std::vector<CommandSpec> createBuiltinSpecs(commands::Availability language);

} // namespace endo
