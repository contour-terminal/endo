// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <span>
#include <string_view>

#include <typedtree/Effects.hpp>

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
    /// What it can do with any of its options. That it writes its result to where the pipeline goes is not in
    /// here, nor that it reads its input or reports an error.
    typedtree::EffectSet effects;
};

/// The built-in commands, sorted by name. The shell has the implementations; a test there compares its table
/// with this one.
///
/// Some effects that a name does not tell: `rm -i` and `mv -i` ask on the terminal, `tail -f` never ends,
/// `find -mtime` compares with the time, `mktemp` makes up a name, `history clear` empties the file, and
/// `dirconfig` runs the files that it allows. `cp` has no `-i` yet, but has the effects of `mv` already.
///
/// What belongs to the session has the effect `state`, which `process` does not imply: its definitions, the
/// jobs, also for `kill %1`, the keys and the history. The variables of the environment have `env`.
inline constexpr auto BuiltinCommands = [] {
    using enum typedtree::Effect;
    return std::to_array<BuiltinCommand>({
        { .name = ".", .use = CommandUse::PromptOnly, .effects = { Process, State } },
        { .name = "basename", .use = CommandUse::Files, .effects = {} },
        { .name = "bg", .use = CommandUse::PromptOnly, .effects = { Process, State } },
        { .name = "bind", .use = CommandUse::PromptOnly, .effects = { State } },
        { .name = "cal", .use = CommandUse::Files, .effects = { Clock } },
        { .name = "cat", .use = CommandUse::Files, .effects = { FsRead } },
        { .name = "cd", .use = CommandUse::Files, .effects = { Env } },
        { .name = "clip", .use = CommandUse::Files, .effects = { Console } },
        { .name = "cp", .use = CommandUse::Files, .effects = { Console, FsRead, FsWrite } },
        { .name = "cut", .use = CommandUse::Files, .effects = { FsRead } },
        { .name = "date", .use = CommandUse::Files, .effects = { Clock } },
        { .name = "dirconfig", .use = CommandUse::PromptOnly, .effects = { Process, State } },
        { .name = "dirname", .use = CommandUse::Files, .effects = {} },
        { .name = "echo", .use = CommandUse::Files, .effects = {} },
        { .name = "exit", .use = CommandUse::PromptOnly, .effects = {} },
        { .name = "export", .use = CommandUse::PromptOnly, .effects = { Env } },
        { .name = "fg", .use = CommandUse::PromptOnly, .effects = { Process, State } },
        { .name = "find", .use = CommandUse::Files, .effects = { FsRead, Clock } },
        { .name = "grep", .use = CommandUse::Files, .effects = { FsRead } },
        { .name = "head", .use = CommandUse::Files, .effects = { FsRead } },
        { .name = "history", .use = CommandUse::PromptOnly, .effects = { FsRead, FsWrite, Env, State } },
        { .name = "hostname", .use = CommandUse::Files, .effects = { Env } },
        { .name = "jobs", .use = CommandUse::PromptOnly, .effects = { Process, State } },
        { .name = "kill", .use = CommandUse::Files, .effects = { Process, State } },
        { .name = "ln", .use = CommandUse::Files, .effects = { FsWrite } },
        { .name = "ls", .use = CommandUse::Files, .effects = { FsRead } },
        { .name = "mkdir", .use = CommandUse::Files, .effects = { FsWrite } },
        { .name = "mktemp", .use = CommandUse::Files, .effects = { FsWrite, Env, Random } },
        { .name = "mv", .use = CommandUse::Files, .effects = { Console, FsRead, FsWrite } },
        { .name = "nproc", .use = CommandUse::Files, .effects = { Env } },
        { .name = "pgrep", .use = CommandUse::Files, .effects = { Env } },
        { .name = "pidof", .use = CommandUse::Files, .effects = { Env } },
        { .name = "pkill", .use = CommandUse::Files, .effects = { Process } },
        { .name = "ps", .use = CommandUse::Files, .effects = { Env } },
        { .name = "pwd", .use = CommandUse::Files, .effects = { Env } },
        { .name = "read", .use = CommandUse::Files, .effects = { Console } },
        { .name = "realpath", .use = CommandUse::Files, .effects = { FsRead } },
        { .name = "rm", .use = CommandUse::Files, .effects = { Console, FsWrite } },
        { .name = "set", .use = CommandUse::PromptOnly, .effects = { Env } },
        { .name = "set-user-var", .use = CommandUse::Files, .effects = { Console } },
        { .name = "sleep", .use = CommandUse::Files, .effects = { Clock } },
        { .name = "sort", .use = CommandUse::Files, .effects = { FsRead } },
        { .name = "source", .use = CommandUse::PromptOnly, .effects = { Process, State } },
        { .name = "source-env", .use = CommandUse::PromptOnly, .effects = { Process, State } },
        { .name = "tail", .use = CommandUse::Files, .effects = { FsRead, Diverge } },
        { .name = "tee", .use = CommandUse::Files, .effects = { FsWrite } },
        { .name = "timeout", .use = CommandUse::Files, .effects = { Process } },
        { .name = "touch", .use = CommandUse::Files, .effects = { FsWrite } },
        { .name = "tr", .use = CommandUse::Files, .effects = {} },
        { .name = "uname", .use = CommandUse::Files, .effects = { Env } },
        { .name = "uniq", .use = CommandUse::Files, .effects = { FsRead } },
        { .name = "unset", .use = CommandUse::PromptOnly, .effects = { Env } },
        { .name = "wait", .use = CommandUse::PromptOnly, .effects = { Process, State } },
        { .name = "wc", .use = CommandUse::Files, .effects = { FsRead } },
        { .name = "which", .use = CommandUse::Files, .effects = { FsRead, Env } },
        { .name = "whoami", .use = CommandUse::Files, .effects = { Env } },
    });
}();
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
