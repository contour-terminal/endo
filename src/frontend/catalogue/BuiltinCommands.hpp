// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <span>
#include <string_view>

namespace endo::frontend
{

/// Where a built-in command can be used.
enum class CommandUse : uint8_t
{
    PromptOnly, ///< It changes the shell itself, so it means nothing in a file.
    Files,      ///< Also in files, behind a `&`.
};

/// A command that Endo implements itself.
struct BuiltinCommand
{
    std::string_view name; ///< The name.
    CommandUse use {};     ///< Where it can be used.
};

/// The built-in commands, sorted by name. The shell has the implementations; a test there compares its table
/// with this one.
inline constexpr auto BuiltinCommands = std::to_array<BuiltinCommand>({
    { .name = ".", .use = CommandUse::PromptOnly },
    { .name = "basename", .use = CommandUse::Files },
    { .name = "bg", .use = CommandUse::PromptOnly },
    { .name = "bind", .use = CommandUse::PromptOnly },
    { .name = "cal", .use = CommandUse::Files },
    { .name = "cat", .use = CommandUse::Files },
    { .name = "cd", .use = CommandUse::Files },
    { .name = "clip", .use = CommandUse::Files },
    { .name = "cp", .use = CommandUse::Files },
    { .name = "cut", .use = CommandUse::Files },
    { .name = "date", .use = CommandUse::Files },
    { .name = "dirconfig", .use = CommandUse::PromptOnly },
    { .name = "dirname", .use = CommandUse::Files },
    { .name = "echo", .use = CommandUse::Files },
    { .name = "exit", .use = CommandUse::PromptOnly },
    { .name = "export", .use = CommandUse::PromptOnly },
    { .name = "fg", .use = CommandUse::PromptOnly },
    { .name = "find", .use = CommandUse::Files },
    { .name = "grep", .use = CommandUse::Files },
    { .name = "head", .use = CommandUse::Files },
    { .name = "history", .use = CommandUse::PromptOnly },
    { .name = "hostname", .use = CommandUse::Files },
    { .name = "jobs", .use = CommandUse::PromptOnly },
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
    { .name = "set", .use = CommandUse::PromptOnly },
    { .name = "set-user-var", .use = CommandUse::PromptOnly },
    { .name = "sleep", .use = CommandUse::Files },
    { .name = "sort", .use = CommandUse::Files },
    { .name = "source", .use = CommandUse::PromptOnly },
    { .name = "source-env", .use = CommandUse::PromptOnly },
    { .name = "tail", .use = CommandUse::Files },
    { .name = "tee", .use = CommandUse::Files },
    { .name = "timeout", .use = CommandUse::Files },
    { .name = "touch", .use = CommandUse::Files },
    { .name = "tr", .use = CommandUse::Files },
    { .name = "uname", .use = CommandUse::Files },
    { .name = "uniq", .use = CommandUse::Files },
    { .name = "unset", .use = CommandUse::PromptOnly },
    { .name = "wait", .use = CommandUse::PromptOnly },
    { .name = "wc", .use = CommandUse::Files },
    { .name = "which", .use = CommandUse::Files },
    { .name = "whoami", .use = CommandUse::Files },
});
static_assert(std::ranges::is_sorted(BuiltinCommands, {}, &BuiltinCommand::name));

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
