// SPDX-License-Identifier: Apache-2.0
// What the parser says about commands with mistakes, and about syntax of the prompt.
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <cstdint>
#include <string>
#include <string_view>

#include <frontend/syntax/TestParser.hpp>

using namespace endo::frontend::syntax;
using Catch::Matchers::ContainsSubstring;
using testing::isSound;
using testing::parsed;
using testing::shown;

namespace
{

/// A source with one mistake.
struct Mistake
{
    std::string_view source;
    uint32_t line;            ///< Where the error is.
    uint32_t column;          ///< Where the error is.
    std::string_view message; ///< A part of the message or the hint.
};

/// Checks that there is one error, where it is and what it says.
void checkMistake(Mistake const& mistake)
{
    auto const result = parsed(mistake.source);
    auto const text = shown(result, mistake.source);
    CAPTURE(mistake.source);
    CHECK_THAT(text, ContainsSubstring(std::string { mistake.message }));
    CHECK(result.diagnostics.size() == 1);
    CHECK(isSound(result.file));
    if (result.diagnostics.empty())
        return;
    CHECK(result.diagnostics.front().range.line == mistake.line);
    CHECK(result.diagnostics.front().range.column == mistake.column);
}

} // namespace

TEST_CASE("Commands without '&' are errors", "[frontend][parser][command]")
{
    constexpr auto Message = std::string_view { "commands in files start with '&'" };
    checkMistake(GENERATE_COPY(values<Mistake>({
        { "ls -la", 1, 1, Message },
        { "cd ..", 1, 1, Message },
        { "cd ../x", 1, 1, Message },
        { "./run.sh", 1, 1, Message },
        { "./run.sh a > b", 1, 1, Message },
        { "../run.sh", 1, 1, Message },
        { "~/run.sh", 1, 1, Message },
        { "/usr/bin/x y", 1, 1, Message },
        { "git commit -m \"x\"", 1, 1, Message },
        { "npm install --save x", 1, 1, Message },
        { "let f () =\n    npm install --save x", 2, 5, Message },
        { "let f () =\n    ./x\nf ()", 2, 5, Message },
        { "ls *.txt", 1, 1, Message },
        { "ls ~", 1, 1, Message },
        { "cd /tmp > /tmp/out.txt", 1, 1, Message },
        { "find /test -type d", 1, 1, Message },
        { "echo hi > >(cat)", 1, 1, Message },
        { "set-user-var A=B value", 1, 1, Message },
    })));
}

TEST_CASE("Syntax of the prompt is an error with its replacement", "[frontend][parser][command]")
{
    constexpr auto Prompt = std::string_view { "only available at the prompt" };
    checkMistake(GENERATE_COPY(values<Mistake>({
        { "& echo `date`", 1, 8, "(& date)?" },
        { "& echo $(date +%s)", 1, 8, "(& date +%s)?" },
        { "let x = $(git log)", 1, 9, "(& git log)?" },
        { "let x = `git log`", 1, 9, "(& git log)?" },
        { "& echo ${HOME}", 1, 8, "env \"HOME\"" },
        { "& echo $HOME", 1, 8, "env \"HOME\"" },
        { "& rm $HOME", 1, 6, "env \"HOME\"" },
        { "& rm ~/$HOME", 1, 8, "env \"HOME\"" },
        { "& rm a$HOME", 1, 7, "env \"HOME\"" },
        { "& rm \"a b\"$c", 1, 11, "env \"c\"" },
        { "& rm \"a $HOME\"", 1, 9, "$\"a {HOME}\"" },
        { "& $EDITOR x", 1, 3, "env \"EDITOR\"" },
        { "& echo $1", 1, 8, "args" },
        { "& echo $@", 1, 8, "args" },
        { "& echo $?", 1, 8, Prompt },
        { "& echo $$", 1, 8, Prompt },
        { "& echo ${X:-1}", 1, 8, Prompt },
        { "& diff <(a) b", 1, 8, Prompt },
        { "& a > >(b)", 1, 7, Prompt },
        { "& a && b", 1, 5, Prompt },
        { "& a&&b", 1, 4, Prompt },
        { "& a\n&& b", 2, 1, Prompt },
        { "& a || b", 1, 5, Prompt },
        { "& a &", 1, 5, Prompt },
        { "& a& b", 1, 4, Prompt },
        { "& get http://x?a=1&b=2", 1, 19, "put the argument in quotes" },
        { "& a | & b", 1, 7, "only the first stage" },
        { "& a |& b", 1, 6, "only the first stage" },
        { "& cat <<EOF", 1, 7, Prompt },
        { "& cat <<-EOF", 1, 7, Prompt },
        { "& cat <<< a", 1, 7, Prompt },
        { "& a >&2", 1, 5, Prompt },
        { "& a 1> b", 1, 5, Prompt },
        { "& a 3> b", 1, 5, Prompt },
        { "& a 2>&3", 1, 5, Prompt },
        { "& a 2>&-", 1, 5, Prompt },
        { "& echo a; rm b", 1, 9, "';' does not separate commands" },
        { "[& a; & b]", 1, 5, "';' does not separate commands" },
        { "& A=1 b", 1, 3, "& { A = \"1\" }" },
        { "& ! a", 1, 3, Prompt },
        { "& [ -f x ]", 1, 3, "not available in files" },
        { "if [ -f x ]; then", 1, 12, "not available in files" },
        { "while a; do", 1, 8, "not available in files" },
        { "export X=1", 1, 1, "let export NAME = value" },
        { "let passthrough f () = & vim", 1, 5, "no longer needed" },
        { "open-json \"f\" as { name: str }", 1, 15, Prompt },
        { "f x |> from-json as Row", 1, 18, Prompt },
        { "ps aux | grep x", 1, 8, Prompt },
    })));
}

TEST_CASE("Mistakes in commands", "[frontend][parser][command]")
{
    checkMistake(GENERATE(values<Mistake>({
        { "&", 1, 2, "expected a command after '&'" },
        { "&\nx", 1, 2, "expected a command after '&'" },
        { "(&)", 1, 3, "expected a command after '&'" },
        { "& a |", 1, 6, "expected a command after '|'" },
        { "& a |\nx", 1, 6, "expected a command after '|'" },
        { "& | a", 1, 3, "expected a command after '&'" },
        { "& a | | b", 1, 7, "expected a command after '|'" },
        { "& > a", 1, 3, "expected a command after '&'" },
        { "& (f) a", 1, 3, "exec" },
        { "& ...a", 1, 3, "exec" },
        { "& a | (f) b", 1, 11, "a function in a pipeline has no arguments" },
        { "& a | (f) > b", 1, 11, "a function in a pipeline has no arguments" },
        { "& a >", 1, 6, "expected a file after '>'" },
        { "& a > | b", 1, 7, "expected a file after '>'" },
        { "& a > ...x", 1, 7, "expected a file after '>'" },
        { "& a b(c)", 1, 6, "$\"…{value}…\"" },
        { "& a (c)b", 1, 8, "$\"…{value}…\"" },
        { "& a (c)//b", 1, 8, "$\"…{value}…\"" },
        { "& a \"b\"(c)", 1, 8, "$\"…{value}…\"" },
        { "& a ...b.c", 1, 5, "...(list)" },
        { "& a ...[b]", 1, 5, "...(list)" },
        { "& a ...b\"c\"", 1, 9, "...(list)" },
        { "& a ->b", 1, 5, "put '->' in quotes" },
        { "& a => b", 1, 5, "put '=>' in quotes" },
        { "& a >= b", 1, 5, "'>=' has no meaning in a command" },
        { "& pip x>=1.0", 1, 8, "'>=' has no meaning in a command" },
        { "& a <- b", 1, 5, "'<-' has no meaning in a command" },
        { "& rm my\\ file", 1, 6, "a '\\' does not change what follows" },
        { "& find . \\( x", 1, 10, "a '\\' does not change what follows" },
        { "& find . -x \\;", 1, 13, "a '\\' does not change what follows" },
        { "& rm \\*", 1, 6, "a '\\' does not change what follows" },
        { "& rm a \\\n  b", 1, 8, "a '\\' does not change what follows" },
        { "& rm {~/a,b}", 1, 6, "'~' only stands for the home directory at the start of a word" },
        { "& rm -r /tmp //server/share", 1, 14, "'//' starts a comment" },
        { "& echo a }", 1, 10, "'}' in quotes" },
        { "& echo a]b", 1, 9, "']' in quotes" },
        { "& echo it's", 1, 10, "is not closed" },
        { "& echo \"a", 1, 8, "is not closed" },
        { "& echo a\u00A0b", 1, 9, "" },
        { "& echo \u201Ca\u201D", 1, 8, "use straight quotes" },
        { "(& echo a\nlet x = 1", 1, 10, "')'" },
        { "& rm 'a\xFF'", 1, 6, "not valid UTF-8" },
        { "& rm $\"{x}\xFF\"", 1, 6, "not valid UTF-8" },
        { "& rm a\xFF", 1, 7, "not valid UTF-8" },
        { "& {} a", 1, 4, "" },
        { "& { A = 1; A = 2 } a", 1, 12, "'A' is set twice" },
        { "& { a-b = 1 } a", 1, 5, "is not the name of an environment variable" },
        { "& { A } a", 1, 5, "expected '=' and a value" },
        { "& { A = 1 }", 1, 12, "expected a command after '}'" },
        { "if & a then b", 1, 4, "put the command in parentheses" },
        { "while & a do b", 1, 7, "put the command in parentheses" },
        { "match & a with | _ -> b", 1, 7, "put the command in parentheses" },
        { "for x in & ls do\n    & rm (x)", 1, 10, "put the command in parentheses" },
        { "if x then & a else b", 1, 15, "'else' would be an argument" },
        { "if x then\n    & a else\n    b", 2, 9, "'else' would be an argument" },
        { "let x = & date in x", 1, 16, "'in' would be an argument" },
        { "match x with | A -> & a | B -> & b", 1, 29, "put '->' in quotes" },
        { "& a\n  requires x", 2, 3, "'requires'" },
    })));
}

TEST_CASE("The parser goes on behind a wrong command", "[frontend][parser][command]")
{
    auto const source = std::string_view { "& a $x\n  $y\n& b && c\n& d\nlet f () =\n  & e `\n  & f\nx" };
    auto const result = parsed(source);
    CAPTURE(shown(result, source));
    CHECK(result.diagnostics.size() == 3);
    CHECK_THAT(print(result.file), ContainsSubstring("(command (run d))"));
    CHECK(print(result.file).ends_with("\nx"));
}
