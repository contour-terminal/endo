// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file BuiltinSpecs.hpp
/// @brief What completion knows of the built-in commands: it is made of the tables in src/commands.

#include <shell/completion/CommandSpec.hpp>
#include <shell/completion/CommandSpecCompleter.hpp>
#include <shell/completion/PathCommandIndex.hpp>

#include <core/platform/ProcessEnvironment.hpp>

#include <memory>
#include <vector>

#include <commands/Table.hpp>
#include <platform/ProcessProvider.hpp>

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

/// @brief Makes the completer for the options, subcommands and arguments of the commands that Endo knows.
/// @param processProvider Lists running programs; must outlive the result.
/// @param pathCommands Lists the programs in the search path; must outlive the result.
/// @param env The environment; must outlive the result.
/// @param language Whose commands it knows, see createBuiltinSpecs().
/// @return The completer.
[[nodiscard]] std::unique_ptr<CommandSpecCompleter> createCommandSpecCompleter(
    ProcessProvider& processProvider,
    PathCommandIndex const& pathCommands,
    core::platform::ProcessEnvironment const& env,
    commands::Availability language);

} // namespace endo
