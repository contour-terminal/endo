// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <string_view>

/// The built-in commands of bash and zsh that a program of the same name cannot replace, since they change
/// the shell itself. macOS has programs such as `/usr/bin/umask` that do nothing and end with 0, so such a
/// name is an error, unless it stands in quotes: rule D5 of docs/internals/prompt.md.
namespace endo::frontend
{

/// A command of another shell.
struct ForeignCommand
{
    std::string_view name; ///< The name.
    std::string_view hint; ///< What to write instead; `{}` stands for the first argument that is no option.
    std::string_view hintInFile = hint; ///< The same for a file, where commands start with `&`.
};

/// What is wrong with such a command; `{}` stands for its name.
inline constexpr auto ForeignCommandMessage =
    std::string_view { "'{}' is a command of other shells, which Endo does not have" };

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

    /// The hints for files, where those for the prompt would be wrong.
    namespace in_file
    {
        inline constexpr auto ProgramHint =
            std::string_view { "write & {} to run the program, or & which {} to find it" };
        inline constexpr auto WhichHint =
            std::string_view { "write & which {}; new programs are found without help" };
        inline constexpr auto DirectoryHint =
            std::string_view { "write & cd; there is no stack of directories" };
        inline constexpr auto LimitHint = std::string_view {
            "write & sh -c \"umask 077; cmd\" for one command; it is not available yet for the shell itself"
        };
        inline constexpr auto OptionHint =
            std::string_view { "options of other shells do not exist; let export X = \"Y\" sets a variable" };
        inline constexpr auto JobHint = std::string_view { "files have no jobs in the background" };
        inline constexpr auto ExitHint = std::string_view { "a script ends with exit 0" };
        inline constexpr auto BindHint =
            std::string_view { R"(write (Shell.bind "ctrl+y" "yank")? in init.endo)" };
    } // namespace in_file
} // namespace detail

/// The commands, sorted by name.
inline constexpr auto ForeignCommands = std::to_array<ForeignCommand>({
    { .name = ":", .hint = "write true" },
    { .name = "alias", .hint = detail::AliasHint },
    { .name = "autoload", .hint = detail::AliasHint },
    { .name = "bindkey", .hint = "use bind", .hintInFile = detail::in_file::BindHint },
    { .name = "builtin", .hint = detail::ProgramHint, .hintInFile = detail::in_file::ProgramHint },
    { .name = "bye", .hint = detail::ExitHint, .hintInFile = detail::in_file::ExitHint },
    { .name = "caller", .hint = detail::ResultHint },
    { .name = "chdir", .hint = "write cd", .hintInFile = "write & cd" },
    { .name = "command", .hint = detail::ProgramHint, .hintInFile = detail::in_file::ProgramHint },
    { .name = "compadd", .hint = detail::CompletionHint },
    { .name = "compctl", .hint = detail::CompletionHint },
    { .name = "compdef", .hint = detail::CompletionHint },
    { .name = "compgen", .hint = detail::CompletionHint },
    { .name = "complete", .hint = detail::CompletionHint },
    { .name = "compopt", .hint = detail::CompletionHint },
    { .name = "coproc", .hint = detail::JobHint, .hintInFile = detail::in_file::JobHint },
    { .name = "declare", .hint = detail::LetHint },
    { .name = "dirs", .hint = detail::DirectoryHint, .hintInFile = detail::in_file::DirectoryHint },
    { .name = "disable", .hint = detail::OptionHint, .hintInFile = detail::in_file::OptionHint },
    { .name = "disown", .hint = detail::JobHint, .hintInFile = detail::in_file::JobHint },
    { .name = "emulate", .hint = detail::OptionHint, .hintInFile = detail::in_file::OptionHint },
    { .name = "enable", .hint = detail::OptionHint, .hintInFile = detail::in_file::OptionHint },
    { .name = "eval",
      .hint = "write the command itself; source-env takes the variables that a script prints",
      .hintInFile = "write & and the command itself; Shell.loadEnvironment in init.endo takes the variables "
                    "that a script prints" },
    { .name = "exec", .hint = "write {}; exit", .hintInFile = "write & {}" },
    { .name = "fc",
      .hint = "Ctrl-R searches the history, and 'history' shows it",
      .hintInFile = "the history is only for the prompt" },
    { .name = "float", .hint = detail::LetHint },
    { .name = "foreach", .hint = detail::LoopHint },
    { .name = "functions", .hint = detail::AliasHint },
    { .name = "getopts", .hint = detail::ParameterHint },
    { .name = "hash", .hint = detail::WhichHint, .hintInFile = detail::in_file::WhichHint },
    { .name = "help",
      .hint = "write {} --help; Tab completes commands, and https://endo-lang.org has the guide",
      .hintInFile = "write & {} --help" },
    { .name = "integer", .hint = detail::LetHint },
    { .name = "limit", .hint = detail::LimitHint, .hintInFile = detail::in_file::LimitHint },
    { .name = "local", .hint = detail::LetHint },
    { .name = "logout", .hint = detail::ExitHint, .hintInFile = detail::in_file::ExitHint },
    { .name = "mapfile", .hint = detail::ArrayHint },
    { .name = "nocorrect", .hint = detail::ProgramHint, .hintInFile = detail::in_file::ProgramHint },
    { .name = "noglob", .hint = detail::ProgramHint, .hintInFile = detail::in_file::ProgramHint },
    { .name = "popd", .hint = detail::DirectoryHint, .hintInFile = detail::in_file::DirectoryHint },
    { .name = "pushd", .hint = detail::DirectoryHint, .hintInFile = detail::in_file::DirectoryHint },
    { .name = "pushln", .hint = detail::DirectoryHint, .hintInFile = detail::in_file::DirectoryHint },
    { .name = "readarray", .hint = detail::ArrayHint },
    { .name = "readonly", .hint = detail::LetHint },
    { .name = "rehash", .hint = detail::WhichHint, .hintInFile = detail::in_file::WhichHint },
    { .name = "return", .hint = detail::ResultHint },
    { .name = "sched", .hint = detail::OptionHint, .hintInFile = detail::in_file::OptionHint },
    { .name = "select", .hint = detail::LoopHint },
    { .name = "set", .hint = detail::OptionHint, .hintInFile = detail::in_file::OptionHint },
    { .name = "setopt", .hint = detail::OptionHint, .hintInFile = detail::in_file::OptionHint },
    { .name = "shift", .hint = detail::ParameterHint },
    { .name = "shopt", .hint = detail::OptionHint, .hintInFile = detail::in_file::OptionHint },
    { .name = "suspend", .hint = detail::JobHint, .hintInFile = detail::in_file::JobHint },
    { .name = "times", .hint = "use time cmd", .hintInFile = "write & time cmd" },
    { .name = "trap", .hint = "write try … finally" },
    { .name = "ttyctl", .hint = detail::OptionHint, .hintInFile = detail::in_file::OptionHint },
    { .name = "type", .hint = detail::WhichHint, .hintInFile = detail::in_file::WhichHint },
    { .name = "typeset", .hint = detail::LetHint },
    { .name = "ulimit", .hint = detail::LimitHint, .hintInFile = detail::in_file::LimitHint },
    { .name = "umask", .hint = detail::LimitHint, .hintInFile = detail::in_file::LimitHint },
    { .name = "unalias", .hint = detail::AliasHint },
    { .name = "unfunction", .hint = detail::AliasHint },
    { .name = "unhash", .hint = detail::WhichHint, .hintInFile = detail::in_file::WhichHint },
    { .name = "unlimit", .hint = detail::LimitHint, .hintInFile = detail::in_file::LimitHint },
    { .name = "unsetopt", .hint = detail::OptionHint, .hintInFile = detail::in_file::OptionHint },
    { .name = "until", .hint = detail::LoopHint },
    { .name = "vared", .hint = "use bind", .hintInFile = detail::in_file::BindHint },
    { .name = "whence", .hint = detail::WhichHint, .hintInFile = detail::in_file::WhichHint },
    { .name = "zle", .hint = "use bind", .hintInFile = detail::in_file::BindHint },
    { .name = "zmodload", .hint = detail::OptionHint, .hintInFile = detail::in_file::OptionHint },
    { .name = "zparseopts", .hint = detail::ParameterHint },
    { .name = "zstyle", .hint = detail::OptionHint, .hintInFile = detail::in_file::OptionHint },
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
