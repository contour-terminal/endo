// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <string_view>

/// The built-in commands of bash and zsh that a program of the same name cannot replace, since they change
/// the shell itself. macOS has programs such as `/usr/bin/umask` that do nothing and end with 0, so at the
/// prompt such a name is an error: rule D5 of docs/internals/prompt.md.
namespace endo::frontend
{

/// A command of another shell.
struct ForeignCommand
{
    std::string_view name; ///< The name.
    std::string_view hint; ///< What to write instead; `{}` stands for the first argument that is no option.
};

namespace detail
{
    inline constexpr auto AliasHint = std::string_view { "write let ll ...args = & ls -l ...args" };
    inline constexpr auto LetHint = std::string_view { "write let x = …" };
    inline constexpr auto ArrayHint = std::string_view { "write let xs = (& cmd | (lines))?" };
    inline constexpr auto ProgramHint =
        std::string_view { "write & {} to run the program, or which {} to find it" };
    inline constexpr auto WhichHint =
        std::string_view { "write which {}; new programs are found without help" };
    inline constexpr auto DirectoryHint = std::string_view { "write cd; there is no stack of directories" };
    inline constexpr auto LimitHint = std::string_view {
        "write sh -c \"umask 077; cmd\" for one command; it is not available yet for the shell itself"
    };
    inline constexpr auto OptionHint =
        std::string_view { "options of other shells do not exist; export X=Y sets a variable" };
    inline constexpr auto CompletionHint = std::string_view { "use Completion.register in a completer" };
    inline constexpr auto JobHint =
        std::string_view { "'jobs' and 'bg' work with jobs; the rest is not available" };
    inline constexpr auto ExitHint = std::string_view { "write exit" };
    inline constexpr auto ParameterHint =
        std::string_view { "give a function parameters, or use 'args' with 'endo -c'" };
    inline constexpr auto LoopHint = std::string_view { "write while not …, or for x in xs do" };
    inline constexpr auto ResultHint = std::string_view { "the last expression of a function is its result" };
} // namespace detail

/// The commands, sorted by name.
inline constexpr auto ForeignCommands = std::to_array<ForeignCommand>({
    { .name = ":", .hint = "write true" },
    { .name = "alias", .hint = detail::AliasHint },
    { .name = "autoload", .hint = detail::AliasHint },
    { .name = "bindkey", .hint = "use bind" },
    { .name = "builtin", .hint = detail::ProgramHint },
    { .name = "bye", .hint = detail::ExitHint },
    { .name = "caller", .hint = detail::ResultHint },
    { .name = "chdir", .hint = "write cd" },
    { .name = "command", .hint = detail::ProgramHint },
    { .name = "compadd", .hint = detail::CompletionHint },
    { .name = "compctl", .hint = detail::CompletionHint },
    { .name = "compdef", .hint = detail::CompletionHint },
    { .name = "compgen", .hint = detail::CompletionHint },
    { .name = "complete", .hint = detail::CompletionHint },
    { .name = "compopt", .hint = detail::CompletionHint },
    { .name = "coproc", .hint = detail::JobHint },
    { .name = "declare", .hint = detail::LetHint },
    { .name = "dirs", .hint = detail::DirectoryHint },
    { .name = "disable", .hint = detail::OptionHint },
    { .name = "disown", .hint = detail::JobHint },
    { .name = "emulate", .hint = detail::OptionHint },
    { .name = "enable", .hint = detail::OptionHint },
    { .name = "eval",
      .hint = "write the command itself; source-env takes the variables that a script prints" },
    { .name = "exec", .hint = "write {}; exit" },
    { .name = "fc", .hint = "Ctrl-R searches the history, and 'history' shows it" },
    { .name = "float", .hint = detail::LetHint },
    { .name = "foreach", .hint = detail::LoopHint },
    { .name = "functions", .hint = detail::AliasHint },
    { .name = "getopts", .hint = detail::ParameterHint },
    { .name = "hash", .hint = detail::WhichHint },
    { .name = "help", .hint = "write {} --help" },
    { .name = "integer", .hint = detail::LetHint },
    { .name = "limit", .hint = detail::LimitHint },
    { .name = "local", .hint = detail::LetHint },
    { .name = "logout", .hint = detail::ExitHint },
    { .name = "mapfile", .hint = detail::ArrayHint },
    { .name = "nocorrect", .hint = detail::ProgramHint },
    { .name = "noglob", .hint = detail::ProgramHint },
    { .name = "popd", .hint = detail::DirectoryHint },
    { .name = "pushd", .hint = detail::DirectoryHint },
    { .name = "pushln", .hint = detail::DirectoryHint },
    { .name = "readarray", .hint = detail::ArrayHint },
    { .name = "readonly", .hint = detail::LetHint },
    { .name = "rehash", .hint = detail::WhichHint },
    { .name = "return", .hint = detail::ResultHint },
    { .name = "sched", .hint = detail::OptionHint },
    { .name = "select", .hint = detail::LoopHint },
    { .name = "set", .hint = detail::OptionHint },
    { .name = "setopt", .hint = detail::OptionHint },
    { .name = "shift", .hint = detail::ParameterHint },
    { .name = "shopt", .hint = detail::OptionHint },
    { .name = "suspend", .hint = detail::JobHint },
    { .name = "times", .hint = "use time cmd" },
    { .name = "trap", .hint = "write try … finally, or time cmd" },
    { .name = "ttyctl", .hint = detail::OptionHint },
    { .name = "type", .hint = detail::WhichHint },
    { .name = "typeset", .hint = detail::LetHint },
    { .name = "ulimit", .hint = detail::LimitHint },
    { .name = "umask", .hint = detail::LimitHint },
    { .name = "unalias", .hint = detail::AliasHint },
    { .name = "unfunction", .hint = detail::AliasHint },
    { .name = "unhash", .hint = detail::WhichHint },
    { .name = "unlimit", .hint = detail::LimitHint },
    { .name = "unsetopt", .hint = detail::OptionHint },
    { .name = "until", .hint = detail::LoopHint },
    { .name = "vared", .hint = "use bind" },
    { .name = "whence", .hint = detail::WhichHint },
    { .name = "where", .hint = detail::WhichHint },
    { .name = "zle", .hint = "use bind" },
    { .name = "zmodload", .hint = detail::OptionHint },
    { .name = "zparseopts", .hint = detail::ParameterHint },
    { .name = "zstyle", .hint = detail::OptionHint },
});

/// @return The command of another shell with this name, or null.
[[nodiscard]] constexpr ForeignCommand const* findForeignCommand(std::string_view name) noexcept
{
    for (auto const& command: ForeignCommands)
        if (command.name == name)
            return &command;
    return nullptr;
}

} // namespace endo::frontend
