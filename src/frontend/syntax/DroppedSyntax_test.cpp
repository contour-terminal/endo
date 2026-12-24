// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/catalogue/BuiltinCommands.hpp>
#include <frontend/catalogue/ForeignCommands.hpp>
#include <frontend/syntax/Parser.hpp>
#include <frontend/syntax/TestWordScope.hpp>

using namespace endo::frontend;
using namespace endo::frontend::syntax;
using syntax::testing::TestWordScope;

namespace
{

/// A line with what it needs, and a part of the message or the hint that it gets.
struct DroppedCase
{
    std::string_view text;
    std::string_view expected;
    std::string_view scope;
};

/// @return Every message and hint of a typed line, one after the other; empty if there is no error.
[[nodiscard]] std::string errorsOf(std::string_view text, std::string_view scope = {})
{
    auto diagnostics = Diagnostics { "" };
    static_cast<void>(parseLine(std::string { text }, TestWordScope { scope }, diagnostics));
    auto result = std::string {};
    for (auto const& diagnostic: diagnostics.all())
        result += diagnostic.message + "\n" + diagnostic.hint + "\n";
    return result;
}

/// @return How often an error is reported for a line.
[[nodiscard]] std::size_t errorCount(std::string_view text)
{
    auto diagnostics = Diagnostics { "" };
    static_cast<void>(parseLine(std::string { text }, TestWordScope { "" }, diagnostics));
    return diagnostics.all().size();
}

/// The built-in commands of bash 5 (`compgen -b`) and zsh 5.9 (`print ${(k)builtins}`), and their words
/// that stand in front of a command.
constexpr auto ShellBuiltins = std::to_array<std::string_view>({
    "-",          ".",
    ":",          "[",
    "alias",      "autoload",
    "bg",         "bind",
    "bindkey",    "break",
    "builtin",    "bye",
    "caller",     "cd",
    "chdir",      "command",
    "compadd",    "comparguments",
    "compcall",   "compctl",
    "compdef",    "compdescribe",
    "compfiles",  "compgen",
    "compgroups", "complete",
    "compopt",    "compquote",
    "compset",    "comptags",
    "comptry",    "compvalues",
    "continue",   "coproc",
    "declare",    "dirs",
    "disable",    "disown",
    "echo",       "echotc",
    "echoti",     "emulate",
    "enable",     "eval",
    "exec",       "exit",
    "export",     "false",
    "fc",         "fg",
    "float",      "foreach",
    "functions",  "getln",
    "getopts",    "hash",
    "help",       "history",
    "integer",    "jobs",
    "kill",       "let",
    "limit",      "local",
    "log",        "logout",
    "mapfile",    "nocorrect",
    "noglob",     "popd",
    "print",      "printf",
    "private",    "pushd",
    "pushln",     "pwd",
    "r",          "read",
    "readarray",  "readonly",
    "rehash",     "return",
    "sched",      "select",
    "set",        "setopt",
    "shift",      "shopt",
    "source",     "suspend",
    "test",       "time",
    "times",      "trap",
    "true",       "ttyctl",
    "type",       "typeset",
    "ulimit",     "umask",
    "unalias",    "unfunction",
    "unhash",     "unlimit",
    "unset",      "unsetopt",
    "until",      "vared",
    "wait",       "whence",
    "where",      "which",
    "zcompile",   "zformat",
    "zle",        "zmodload",
    "zparseopts", "zregexparse",
    "zstyle",
});

/// Those that are neither a command of Endo nor in a table, and why.
struct OtherBuiltin
{
    std::string_view name;
    std::string_view reason;
};

constexpr auto OtherBuiltins = std::to_array<OtherBuiltin>({
    { .name = "-", .reason = "no word of the language; it is no program either" },
    { .name = "[", .reason = "the test of the first table" },
    { .name = "break", .reason = "a construct" },
    { .name = "continue", .reason = "a construct" },
    { .name = "false", .reason = "a truth word" },
    { .name = "let", .reason = "a construct" },
    { .name = "private", .reason = "a construct" },
    { .name = "true", .reason = "a truth word" },
    { .name = "comparguments", .reason = "only inside the completion of zsh" },
    { .name = "compcall", .reason = "only inside the completion of zsh" },
    { .name = "compdescribe", .reason = "only inside the completion of zsh" },
    { .name = "compfiles", .reason = "only inside the completion of zsh" },
    { .name = "compgroups", .reason = "only inside the completion of zsh" },
    { .name = "compquote", .reason = "only inside the completion of zsh" },
    { .name = "compset", .reason = "only inside the completion of zsh" },
    { .name = "comptags", .reason = "only inside the completion of zsh" },
    { .name = "comptry", .reason = "only inside the completion of zsh" },
    { .name = "compvalues", .reason = "only inside the completion of zsh" },
    { .name = "echotc", .reason = "a terminal capability; there is no program" },
    { .name = "echoti", .reason = "a terminal capability; there is no program" },
    { .name = "getln", .reason = "there is no program" },
    { .name = "log", .reason = "a program of macOS" },
    { .name = "print", .reason = "a function of the library" },
    { .name = "printf", .reason = "a program that does the same" },
    { .name = "r", .reason = "built in only in zsh" },
    { .name = "test", .reason = "a program that does the same" },
    { .name = "time", .reason = "stays a command of Endo" },
    { .name = "where", .reason = "a program of Windows" },
    { .name = "which", .reason = "a function of the library and a program" },
    { .name = "zcompile", .reason = "there is no program" },
    { .name = "zformat", .reason = "there is no program" },
    { .name = "zregexparse", .reason = "there is no program" },
});

} // namespace

TEST_CASE("Dropped syntax is an error that names the replacement", "[frontend][prompt][dropped]")
{
    auto const cases = std::to_array<DroppedCase>({
        { .text = "echo $((1 + 2))", .expected = "(1 + 2)" },
        { .text = "$((1 + 2))", .expected = "(1 + 2)" },
        { .text = "echo ${EDITOR:-vim}", .expected = R"(env "EDITOR")" },
        { .text = "echo ${#PATH}", .expected = R"(env "PATH")" },
        { .text = "${x:-y}", .expected = R"(env "x")" },
        { .text = "echo $1", .expected = "args" },
        { .text = "$1 a", .expected = "args" },
        { .text = "set -euo pipefail", .expected = "options" },
        { .text = "set a b", .expected = "export X=Y" },
        { .text = "echo $$", .expected = "'jobs'" },
        { .text = "kill $!", .expected = "'jobs'" },
        { .text = "echo `date`", .expected = "$(date)" },
        { .text = "`date`", .expected = "$(date)" },
        { .text = R"(echo $'a\tb')", .expected = R"(")" },
        { .text = "[ -f a.txt ] && echo yes", .expected = "test" },
        { .text = R"([ "$HOME" ])", .expected = "test" },
        { .text = "[ $a = b ]", .expected = "test" },
        { .text = "[[ -f a.txt ]]", .expected = "test" },
        { .text = "! grep -q a f", .expected = "||" },
        { .text = "!!", .expected = "Ctrl-R" },
        { .text = "sudo !!", .expected = "Ctrl-R" },
        { .text = "echo !$", .expected = "Ctrl-R" },
        { .text = "for f in *.txt; do echo $f; done",
          .expected = "write for f in (& ls -d *.txt | (lines))? do & cmd (f), without" },
        { .text = "for i in $(seq 3); do echo $i; done",
          .expected = "write for i in (& seq 3 | (lines))? do & cmd (i), without" },
        // Several commands are more than one pipeline.
        { .text = "for i in $(ls; pwd); do echo $i; done",
          .expected = R"(write for x in ["a"; "b"] do & cmd (x), without)" },
        { .text = "for i in $(ls a || ls b); do echo $i; done",
          .expected = R"(write for x in ["a"; "b"] do & cmd (x), without)" },
        { .text = "for i in $(cd a && ls); do echo $i; done",
          .expected = R"(write for x in ["a"; "b"] do & cmd (x), without)" },
        { .text = "for i in $(ls | sort); do echo $i; done",
          .expected = "write for i in (& ls | sort | (lines))? do & cmd (i), without" },
        { .text = "for x in a b; do echo $x; done",
          .expected = R"(write for x in ["a"; "b"] do & cmd (x), without)" },
        { .text = "for x in \"$@\"; do echo $x; done",
          .expected = R"(write for x in ["a"; "b"] do & cmd (x), without)" },
        { .text = "while read line; do echo $line; done < a.txt", .expected = "do & cmd" },
        { .text = "if [ -f a.txt ]; then cat a.txt; fi", .expected = "then & cmd" },
        { .text = "case $1 in a) echo a;; esac", .expected = "match" },
        { .text = "function f { echo a; }", .expected = "let f () = & cmd" },
        { .text = R"(mkcd() { mkdir -p "$1" && cd "$1"; })", .expected = "let mkcd () = & cmd" },
        { .text = "(cd sub && make)", .expected = "cd" },
        { .text = "{ echo a; echo b; } > out.txt", .expected = "{" },
        { .text = "diff <(ls dir1) <(ls dir2)", .expected = "not available yet" },
        { .text = "echo hi > >(cat)", .expected = "not available yet" },
        { .text = "make 2>&-", .expected = "2>/dev/null" },
        { .text = "echo a >&3", .expected = "channels" },
        { .text = "PATH+=:/opt/bin", .expected = "export PATH=$PATH:/opt/bin" },
        { .text = "NAME+=foo", .expected = "export NAME=${NAME}foo" },
        { .text = "NAME+=\"a b\" c", .expected = "export NAME=$NAME\"a b\"\n" },
        { .text = "x+=1", .expected = "export x=${x}1, or x <- x + 1" },
        { .text = "files=(a b c)", .expected = "let files" },
        { .text = "make |& tee build.log", .expected = "2>&1 |" },
        { .text = "> app.log", .expected = "true > app.log" },
        { .text = R"(\ls -l)", .expected = "& ls" },
        { .text = "open-json a.json as Config", .expected = "Json.query" },
    });
    for (auto const& [text, expected, scope]: cases)
    {
        auto const errors = errorsOf(text, scope);
        CAPTURE(text, errors);
        CHECK(errors.contains(expected));
        CHECK_FALSE(errors.contains("only available at the prompt"));
        CHECK(errorCount(text) == 1);
    }
}

TEST_CASE("Dropped syntax leaves right lines alone", "[frontend][prompt][dropped]")
{
    for (auto const* const text: { "[1; 2]",
                                   "[ x ]",
                                   "[ -1 ]",
                                   "[ -x ]",
                                   "[ -x + 1 ]",
                                   "[ 1; 2 ]",
                                   "{ name = \"a\"; size = 3 }",
                                   "if x then println \"a\"",
                                   "for x in [1] do println x",
                                   "echo 'a !! b'",
                                   "echo a!b",
                                   "grep -v '|&' f",
                                   "ls > out.txt",
                                   R"(exec "ls" ["-l"])",
                                   "where python",
                                   "open-webui serve --a as b",
                                   "{ println \"a\"; x; }",
                                   "(ls \"a\")?" })
    {
        CAPTURE(text);
        CHECK(errorsOf(text, "let x = true").empty());
    }
}

TEST_CASE("A command of another shell is an error at the prompt", "[frontend][prompt][dropped]")
{
    for (auto const& command: ForeignCommands)
    {
        auto const text = std::string { command.name } + " a";
        CAPTURE(text, errorsOf(text));
        CHECK(errorsOf(text).contains("command of other shells"));
    }
    auto const cases = std::to_array<DroppedCase>({
        { .text = "umask 077", .expected = "sh -c" },
        { .text = "& umask 077", .expected = "sh -c" },
        { .text = "ls | command cat", .expected = "which" },
        { .text = "alias", .expected = "let ll ...args = & ls -l ...args" },
        { .text = "alias g=git", .expected = "write let g ...args = & git ...args" },
        { .text = "alias ll='ls -la'", .expected = "write let ll ...args = & ls -la ...args" },
        { .text = "alias l='ls | head'", .expected = "let ll ...args = & ls -l ...args" },
        { .text = "command -v node", .expected = "which node" },
        { .text = "type git", .expected = "which git" },
        { .text = "exec zsh -l", .expected = "exit" },
        { .text = "trap 'rm -f tmp' EXIT", .expected = "finally" },
        { .text = "return 1", .expected = "last expression" },
        { .text = "until false; do date; done", .expected = "while not" },
        { .text = "complete -W \"a b\" tool", .expected = "Completion.register" },
        { .text = "help", .expected = "--help" },
        { .text = "eval $(ssh-agent)", .expected = "source-env" },
        { .text = "echo a && logout", .expected = "exit" },
    });
    for (auto const& [text, expected, scope]: cases)
    {
        auto const errors = errorsOf(text, scope);
        CAPTURE(text, errors);
        CHECK(errors.contains(expected));
        CHECK(errorCount(text) == 1);
    }
}

TEST_CASE("A name of the user, or quotes, win over a command of another shell", "[frontend][prompt][dropped]")
{
    CHECK(errorsOf("alias 3", "let alias x = x").empty());
    CHECK(errorsOf(R"("umask" 077)").empty());
    CHECK(errorsOf("& \"umask\" 077").empty());
}

TEST_CASE("Every built-in command of bash and zsh is accounted for", "[frontend][prompt][dropped]")
{
    for (auto const name: ShellBuiltins)
    {
        CAPTURE(name);
        auto const isOther =
            std::ranges::any_of(OtherBuiltins, [&](OtherBuiltin const& other) { return other.name == name; });
        CHECK((findBuiltinCommand(name) != nullptr || findForeignCommand(name) != nullptr || isOther));
    }
}

TEST_CASE("The commands of other shells are sorted by name", "[frontend][prompt][dropped]")
{
    CHECK(std::ranges::is_sorted(ForeignCommands, {}, &ForeignCommand::name));
}
