// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file PromptCommands.hpp
/// @brief The commands that work on the shell itself: `jobs`, `fg`, `bg`, `wait`, `unset`, `set-user-var`,
/// `history`, `bind`, `dirconfig`, `source` and `source-env`.

#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>

#include <commands/CommandError.hpp>
#include <commands/CommandWord.hpp>
#include <commands/Pipeline.hpp>
#include <commands/Table.hpp>

namespace endo::commands
{

/// What only the shell can do.
enum class PromptRequest : std::uint8_t
{
    History,         ///< `history`.
    Bind,            ///< `bind`.
    DirectoryConfig, ///< `dirconfig`.
    Source,          ///< `source` and `.`.
};

/// Where what a command prints goes.
enum class OutputPlace : std::uint8_t
{
    Elsewhere, ///< To a file, a program or a value: plain text.
    Terminal,  ///< To a terminal, so it can have colors.
};

/// The part of the shell that the commands of the prompt need. Called on the thread that called run(), while
/// a program may be running. So nothing here may run another program of the prompt: what `source` asks for is
/// noted, and runs once the current one has ended.
class PromptCommands
{
  public:
    PromptCommands() = default;
    PromptCommands(PromptCommands const&) = delete;
    PromptCommands(PromptCommands&&) = delete;
    PromptCommands& operator=(PromptCommands const&) = delete;
    PromptCommands& operator=(PromptCommands&&) = delete;
    virtual ~PromptCommands() = default;

    /// Does what a command asks for.
    /// @param request The command.
    /// @param arguments Its arguments, without its name.
    /// @param place Where the result goes.
    /// @return What it prints, with its line ends; or what is wrong.
    [[nodiscard]] virtual std::expected<std::string, CommandError> run(PromptRequest request,
                                                                       std::span<CommandWord const> arguments,
                                                                       OutputPlace place) = 0;

    /// Tells the terminal a variable, as `set-user-var` does. Does nothing without a terminal.
    /// @param name Its name: letters, digits, `_`, `.` and `-`, at least one.
    /// @param value Its value.
    virtual void setUserVariable(std::string_view name, std::string_view value) = 0;
};

/// @return The commands that runPromptCommand() knows, sorted by name, for help and completion. None has a
///         `run`.
[[nodiscard]] std::span<CommandDescription const> promptCommandTable() noexcept;

struct JobInfo;

/// @param job A job.
/// @return Its line in the output of `jobs`, without the line end.
[[nodiscard]] std::string describeJob(JobInfo const& job);

/// @param name The name of a built-in command.
/// @return Whether runPromptCommand() knows it. Such a command is not in commandTable().
[[nodiscard]] bool isPromptCommand(std::string_view name) noexcept;

/// Does the work of a command of the prompt. Only run() calls this.
/// @param name Its name, for which isPromptCommand() is true.
/// @param arguments Its arguments, without its name.
/// @param services What it needs.
/// @param place Where the result goes.
/// @return What it prints, or how it ended; `fg` and `wait` end as the job does.
[[nodiscard]] PipelineResult runPromptCommand(std::string_view name,
                                              std::span<CommandWord const> arguments,
                                              Services& services,
                                              OutputPlace place);

} // namespace endo::commands
