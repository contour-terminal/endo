// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <span>
#include <string>
#include <string_view>

namespace endo::frontend
{

/// Where a built-in command can be used.
enum class CommandUse : uint8_t
{
    PromptOnly, ///< It changes the shell itself, so it means nothing in a file.
    Files,      ///< Also in files, behind a `&`.
};

/// Where a built-in command can stand in a pipeline.
enum class CommandPlacement : uint8_t
{
    Anywhere,
    First,     ///< Only in front of others, which can read what it prints.
    OnlyStage, ///< Only alone: it reads and prints nothing, and changes the shell itself.
};

/// In what code a command that only the prompt has can stand.
enum class CommandScope : uint8_t
{
    Everywhere, ///< Also in functions.
    /// Only in top-level code, also in a branch or loop there: of a typed line, of init.endo and of a file
    /// that `source` runs. A function could run a changed file later without anybody being asked.
    TopLevel,
    TypedLine, ///< The same, but only of a typed line.
};

/// A command that Endo implements itself.
struct BuiltinCommand
{
    std::string_view name;         ///< The name.
    CommandUse use {};             ///< Where it can be used.
    CommandPlacement placement {}; ///< Where it can stand in a pipeline.
    CommandScope scope {};         ///< In what code it can stand, if it is PromptOnly.
};

/// The built-in commands, sorted by name. The shell has the implementations; a test there compares its table
/// with this one.
inline constexpr auto BuiltinCommands = std::to_array<BuiltinCommand>({
    { .name = ".",
      .use = CommandUse::PromptOnly,
      .placement = CommandPlacement::OnlyStage,
      .scope = CommandScope::TopLevel },
    { .name = "basename", .use = CommandUse::Files },
    { .name = "bg", .use = CommandUse::PromptOnly, .placement = CommandPlacement::OnlyStage },
    { .name = "bind", .use = CommandUse::PromptOnly, .placement = CommandPlacement::OnlyStage },
    { .name = "cal", .use = CommandUse::Files },
    { .name = "cat", .use = CommandUse::Files },
    { .name = "cd", .use = CommandUse::Files, .placement = CommandPlacement::OnlyStage },
    { .name = "clip", .use = CommandUse::Files },
    { .name = "cp", .use = CommandUse::Files },
    { .name = "cut", .use = CommandUse::Files },
    { .name = "date", .use = CommandUse::Files },
    { .name = "dirconfig",
      .use = CommandUse::PromptOnly,
      .placement = CommandPlacement::OnlyStage,
      .scope = CommandScope::TypedLine },
    { .name = "dirname", .use = CommandUse::Files },
    { .name = "echo", .use = CommandUse::Files },
    { .name = "exit", .use = CommandUse::PromptOnly, .placement = CommandPlacement::OnlyStage },
    { .name = "export", .use = CommandUse::PromptOnly, .placement = CommandPlacement::OnlyStage },
    { .name = "fg", .use = CommandUse::PromptOnly, .placement = CommandPlacement::OnlyStage },
    { .name = "find", .use = CommandUse::Files },
    { .name = "grep", .use = CommandUse::Files },
    { .name = "head", .use = CommandUse::Files },
    { .name = "history", .use = CommandUse::PromptOnly, .placement = CommandPlacement::First },
    { .name = "hostname", .use = CommandUse::Files },
    { .name = "jobs", .use = CommandUse::PromptOnly, .placement = CommandPlacement::First },
    { .name = "kill", .use = CommandUse::Files },
    { .name = "ln", .use = CommandUse::Files },
    { .name = "ls", .use = CommandUse::Files },
    { .name = "mkdir", .use = CommandUse::Files },
    { .name = "mktemp", .use = CommandUse::Files },
    { .name = "mv", .use = CommandUse::Files },
    { .name = "nproc", .use = CommandUse::Files },
    { .name = "pgrep", .use = CommandUse::Files },
    { .name = "pidof", .use = CommandUse::Files },
    { .name = "pkill", .use = CommandUse::Files },
    { .name = "ps", .use = CommandUse::Files },
    { .name = "pwd", .use = CommandUse::Files },
    { .name = "read", .use = CommandUse::Files },
    { .name = "realpath", .use = CommandUse::Files },
    { .name = "rm", .use = CommandUse::Files },
    { .name = "set", .use = CommandUse::PromptOnly, .placement = CommandPlacement::OnlyStage },
    { .name = "set-user-var", .use = CommandUse::Files },
    { .name = "sleep", .use = CommandUse::Files },
    { .name = "sort", .use = CommandUse::Files },
    { .name = "source",
      .use = CommandUse::PromptOnly,
      .placement = CommandPlacement::OnlyStage,
      .scope = CommandScope::TopLevel },
    { .name = "source-env", .use = CommandUse::PromptOnly, .placement = CommandPlacement::OnlyStage },
    { .name = "tail", .use = CommandUse::Files },
    { .name = "tee", .use = CommandUse::Files },
    { .name = "timeout", .use = CommandUse::Files },
    { .name = "touch", .use = CommandUse::Files },
    { .name = "tr", .use = CommandUse::Files },
    { .name = "uname", .use = CommandUse::Files },
    { .name = "uniq", .use = CommandUse::Files },
    { .name = "unset", .use = CommandUse::PromptOnly, .placement = CommandPlacement::OnlyStage },
    { .name = "wait", .use = CommandUse::PromptOnly, .placement = CommandPlacement::OnlyStage },
    { .name = "wc", .use = CommandUse::Files },
    { .name = "which", .use = CommandUse::Files },
    { .name = "whoami", .use = CommandUse::Files },
});
static_assert(std::ranges::is_sorted(BuiltinCommands, {}, &BuiltinCommand::name));

/// @param file The path of a file.
/// @return Whether `source` and `.` run it. Those of other shells are none of theirs.
[[nodiscard]] constexpr bool canBeSourced(std::string_view file) noexcept
{
    return file.ends_with(".endo");
}

/// @param command `source` or `.`.
/// @return What to say about any other file.
[[nodiscard]] inline std::string notSourcedMessage(std::string_view command)
{
    return std::format("'{}' runs a file of Endo, whose name ends with '.endo'", command);
}

/// What to do with such a file.
inline constexpr auto NotSourcedHint = std::string_view {
    "write source-env and the file to take over the variables that a script of another shell sets"
};

/// Programs in daily use that have the name of a function of the library, sorted. At the start of a line,
/// such a name means the program. The list is fixed, so what a line means does not depend on what is
/// installed.
inline constexpr auto ProgramsNamedLikeFunctions =
    std::to_array<std::string_view>({ "env", "fold", "join", "last", "split", "sum", "time", "zip" });
static_assert(std::ranges::is_sorted(ProgramsNamedLikeFunctions));

/// @param name The name of a program.
/// @return The built-in command of that name, or null if there is none.
[[nodiscard]] constexpr BuiltinCommand const* findBuiltinCommand(std::string_view name) noexcept
{
    auto const rows = std::span { BuiltinCommands };
    auto const row = std::ranges::lower_bound(rows, name, {}, &BuiltinCommand::name);
    return row != rows.end() && row->name == name ? &*row : nullptr;
}

} // namespace endo::frontend
