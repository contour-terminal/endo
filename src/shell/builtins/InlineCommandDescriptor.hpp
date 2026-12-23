// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file InlineCommandDescriptor.hpp
/// @brief Single source of truth for inline builtin command metadata.
///
/// Each inline builtin is described by one InlineCommandDescriptor entry.
/// This drives: dispatch, arg parsing, help generation, completion specs,
/// and LSP builtin descriptors. Most entries come from src/commands/Table.cpp; the
/// shell adds those of the commands that need its own state.

#include <shell/completion/CommandSpec.hpp>

#include <endo-language/builtins/BuiltinSignatures.hpp>

#include <CoreVM/CoreVM.hpp>

#include <core/platform/Types.hpp>

#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include <commands/Table.hpp>

namespace endo
{

class Shell;

using commands::generateInlineHelp;
using commands::InlineOptionDef;
using commands::InlinePositionalQuery;

/// @brief Single source of truth for an inline builtin command.
///
/// Drives: dispatch, arg parsing, help generation, completion specs,
/// and LSP builtin descriptors.
struct InlineCommandDescriptor: commands::CommandDescription
{
    // A plain function pointer taking the Shell, not a pointer to a Shell member: under the
    // Microsoft ABI a member function pointer's size depends on whether Shell is complete where
    // it is first used, so this struct's layout would differ between translation units.
    using ShellFunction = int (*)(Shell& shell,
                                  CoreVM::CoreStringArray const& args,
                                  core::platform::NativeHandle outputFd,
                                  core::platform::NativeHandle stdinFd);

    ShellFunction shellFunction = nullptr; ///< Implementation, if it is the shell's own; else null.

    /// @brief Runs the shell's implementation, or the one in src/commands.
    [[nodiscard]] int execute(Shell& shell,
                              CoreVM::CoreStringArray const& args,
                              core::platform::NativeHandle outputFd,
                              core::platform::NativeHandle stdinFd) const;
    // Defined out-of-line in InlineCommandDescriptors.cpp
};

/// @brief Generates the completion CommandSpec for a single command descriptor.
///
/// Shared by generateBuiltinCompletionSpecs() and by commands that carry a descriptor
/// without being in the dispatch table (see whichDescriptor()).
///
/// @param desc The command descriptor to convert.
/// @return The completion spec: options (plus an implicit -h/--help) and positional args.
[[nodiscard]] CommandSpec specFromInlineDescriptor(InlineCommandDescriptor const& desc);

/// @brief Generates CommandSpec entries for completion from inline command descriptors.
[[nodiscard]] std::vector<CommandSpec> generateBuiltinCompletionSpecs(
    std::span<InlineCommandDescriptor const> descriptors);

/// @brief Generates BuiltinInfo entries for LSP/completion from inline command descriptors.
[[nodiscard]] std::vector<BuiltinInfo> inlineBuiltinInfos(
    std::span<InlineCommandDescriptor const> descriptors);

/// @brief Names of the inline builtins that run inside the shell and never spawn a program
/// (`spawnsChild` unset), for the parser's environment block check (Parser::setInProcessCommands).
[[nodiscard]] std::unordered_set<std::string> inProcessInlineBuiltinNames(
    std::span<InlineCommandDescriptor const> descriptors);

} // namespace endo
