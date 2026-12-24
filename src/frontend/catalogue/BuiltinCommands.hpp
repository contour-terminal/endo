// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <span>
#include <string>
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
    /// What it can do with any of its options. That it writes its result to where the pipeline goes is not in
    /// here, nor that it reads its input or reports an error.
    typedtree::EffectSet effects;
    bool runsProgram = false; ///< Whether it runs a program, whose name and arguments stand behind its own.
};

/// The built-in commands, sorted by name. The shell has the implementations; a test there compares its table
/// with this one.
///
/// Some effects that a name does not tell: `rm -i` and `mv -i` ask on the terminal, `tail -f` never ends,
/// `find -mtime` compares with the time, `mktemp` makes up a name, `history clear` empties the file, and
/// `dirconfig` runs the files that it allows. `cp` has no `-i` yet, but has the effects of `mv` already.
///
/// What belongs to the session has the effect `state`, which `process` does not imply: its definitions, the
/// jobs, also for `kill %1`, the keys and the history. So does whatever changes the working directory or the
/// environment, beside `env`, since all parts of a program share them. Reading them is only `env`.
inline constexpr auto BuiltinCommands = [] {
    using enum typedtree::Effect;
    return std::to_array<BuiltinCommand>({
        { .name = ".",
          .use = CommandUse::PromptOnly,
          .placement = CommandPlacement::OnlyStage,
          .scope = CommandScope::TopLevel,
          .effects = { Process, State } },
        { .name = "basename", .use = CommandUse::Files, .effects = {} },
        { .name = "bg",
          .use = CommandUse::PromptOnly,
          .placement = CommandPlacement::OnlyStage,
          .effects = { Process, State } },
        { .name = "bind",
          .use = CommandUse::PromptOnly,
          .placement = CommandPlacement::OnlyStage,
          .effects = { State } },
        { .name = "cal", .use = CommandUse::Files, .effects = { Clock } },
        { .name = "cat", .use = CommandUse::Files, .effects = { FsRead } },
        { .name = "cd",
          .use = CommandUse::Files,
          .placement = CommandPlacement::OnlyStage,
          .effects = { Env, State } },
        { .name = "clip", .use = CommandUse::Files, .effects = { Console } },
        { .name = "cp", .use = CommandUse::Files, .effects = { Console, FsRead, FsWrite } },
        { .name = "cut", .use = CommandUse::Files, .effects = { FsRead } },
        { .name = "date", .use = CommandUse::Files, .effects = { Clock } },
        { .name = "dirconfig",
          .use = CommandUse::PromptOnly,
          .placement = CommandPlacement::OnlyStage,
          .scope = CommandScope::TypedLine,
          .effects = { Process, State } },
        { .name = "dirname", .use = CommandUse::Files, .effects = {} },
        { .name = "echo", .use = CommandUse::Files, .effects = {} },
        { .name = "exit",
          .use = CommandUse::PromptOnly,
          .placement = CommandPlacement::OnlyStage,
          .effects = {} },
        { .name = "export",
          .use = CommandUse::PromptOnly,
          .placement = CommandPlacement::OnlyStage,
          .effects = { Env, State } },
        { .name = "fg",
          .use = CommandUse::PromptOnly,
          .placement = CommandPlacement::OnlyStage,
          .effects = { Process, State } },
        { .name = "find", .use = CommandUse::Files, .effects = { FsRead, Clock } },
        { .name = "grep", .use = CommandUse::Files, .effects = { FsRead } },
        { .name = "head", .use = CommandUse::Files, .effects = { FsRead } },
        { .name = "history",
          .use = CommandUse::PromptOnly,
          .placement = CommandPlacement::First,
          .effects = { FsRead, FsWrite, Env, State } },
        { .name = "hostname", .use = CommandUse::Files, .effects = { Env } },
        { .name = "jobs",
          .use = CommandUse::PromptOnly,
          .placement = CommandPlacement::First,
          .effects = { Process, State } },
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
        { .name = "set",
          .use = CommandUse::PromptOnly,
          .placement = CommandPlacement::OnlyStage,
          .effects = { Env, State } },
        { .name = "set-user-var", .use = CommandUse::Files, .effects = { Console } },
        { .name = "sleep", .use = CommandUse::Files, .effects = { Clock } },
        { .name = "sort", .use = CommandUse::Files, .effects = { FsRead } },
        { .name = "source",
          .use = CommandUse::PromptOnly,
          .placement = CommandPlacement::OnlyStage,
          .scope = CommandScope::TopLevel,
          .effects = { Process, State } },
        { .name = "source-env",
          .use = CommandUse::PromptOnly,
          .placement = CommandPlacement::OnlyStage,
          .effects = { Process, State } },
        { .name = "tail", .use = CommandUse::Files, .effects = { FsRead, Diverge } },
        { .name = "tee", .use = CommandUse::Files, .effects = { FsWrite } },
        { .name = "timeout", .use = CommandUse::Files, .effects = { Process }, .runsProgram = true },
        { .name = "touch", .use = CommandUse::Files, .effects = { FsWrite } },
        { .name = "tr", .use = CommandUse::Files, .effects = {} },
        { .name = "uname", .use = CommandUse::Files, .effects = { Env } },
        { .name = "uniq", .use = CommandUse::Files, .effects = { FsRead } },
        { .name = "unset",
          .use = CommandUse::PromptOnly,
          .placement = CommandPlacement::OnlyStage,
          .effects = { Env, State } },
        { .name = "wait",
          .use = CommandUse::PromptOnly,
          .placement = CommandPlacement::OnlyStage,
          .effects = { Process, State } },
        { .name = "wc", .use = CommandUse::Files, .effects = { FsRead } },
        { .name = "which", .use = CommandUse::Files, .effects = { FsRead, Env } },
        { .name = "whoami", .use = CommandUse::Files, .effects = { Env } },
    });
}();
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
