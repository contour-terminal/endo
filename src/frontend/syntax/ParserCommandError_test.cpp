// SPDX-License-Identifier: Apache-2.0
// What the parser says about commands with mistakes, and about syntax of the prompt.
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <cstddef>
#include <cstdint>
#include <format>
#include <ranges>
#include <string>
#include <string_view>

#include <frontend/syntax/TestHint.hpp>
#include <frontend/syntax/TestParser.hpp>

using namespace endo::frontend::syntax;
using Catch::Matchers::ContainsSubstring;
using testing::brokenHints;
using testing::isSound;
using testing::outcome;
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
    CHECK(brokenHints(result).empty());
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
        { "& rm \"a $HOME\"", 1, 9, "$\"a {env \"HOME\"" },
        { "& $EDITOR x", 1, 3, "env \"EDITOR\"" },
        { "& echo $1", 1, 8, "args" },
        { "& echo $@", 1, 8, "args" },
        { "& echo $?", 1, 8, Prompt },
        { "& echo $$", 1, 8, "'jobs'" },
        { "& echo ${X:-1}", 1, 8, "env \"X\"" },
        { "& diff <(a) b", 1, 8, "not available yet" },
        { "& a > >(b)", 1, 7, "not available yet" },
        { "& a && b", 1, 5, Prompt },
        { "& a&&b", 1, 4, Prompt },
        { "& a\n&& b", 2, 1, Prompt },
        { "& a || b", 1, 5, Prompt },
        { "& a &", 1, 5, Prompt },
        { "& a& b", 1, 4, Prompt },
        { "& get http://x?a=1&b=2", 1, 19, "put the argument in quotes" },
        { "& a | & b", 1, 7, "only the first stage" },
        { "& a |& b", 1, 6, "only the first stage" },
        { "& cat <<EOF", 1, 7, "no here-documents in files" },
        { "& cat <<-EOF", 1, 7, "no here-documents in files" },
        { "& cat <<< a", 1, 7, Prompt },
        { "& a >&2", 1, 5, Prompt },
        { "& a 1> b", 1, 5, "2>/dev/null" },
        { "& a 3> b", 1, 5, "2>/dev/null" },
        { "& a 2>&3", 1, 5, "2>/dev/null" },
        { "& a 2>&-", 1, 5, "2>/dev/null" },
        { "& echo a; rm b", 1, 9, "';' does not separate commands" },
        { "[& a; & b]", 1, 5, "';' does not separate commands" },
        { "& A=1 b", 1, 3, "& { A = \"1\" }" },
        { "& ! a", 1, 3, "does not negate" },
        { "& [ -f x ]", 1, 3, "not available in files" },
        { "if [ -f x ]; then", 1, 12, "not available in files" },
        { "while a; do", 1, 8, "not available in files" },
        { "export X=1", 1, 1, "let export X = \"1\"" },
        { "let passthrough f () = & vim", 1, 5, "no longer needed" },
        { "open-json \"f\" as { name: str }", 1, 15, "Json.query" },
        { "f x |> from-json as Row", 1, 18, "Json.query" },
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
        { "& a >", 1, 5, "'>' has no file behind it" },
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
        // Otherwise the argument would be missing without a word.
        { "& git //*", 1, 7, "'//' starts a comment" },
        { "& git //?a", 1, 7, "'//' starts a comment" },
        { "& git ///{a,b}", 1, 7, "'//' starts a comment" },
        { "& git //server", 1, 7, "'//' starts a comment" },
        { "& git //\"a b\"/c", 1, 7, "'//' starts a comment" },
        { "& git ///a/b", 1, 7, "'//' starts a comment" },
        { "& ls //", 1, 6, "'//' starts a comment" },
        { "& //*", 1, 3, "'//' starts a comment" },
        { "& a > b //*", 1, 9, "'//' starts a comment" },
        { "& a | (f) //x\n    | (g)", 1, 11, "'//' starts a comment" },
        { "& a | //x\n    (f)", 1, 7, "'//' starts a comment" },
        { "& //x\n    { A = \"b\" } c", 1, 3, "'//' starts a comment" },
        { "& { //x\n    A = \"b\" } c", 1, 5, "'//' starts a comment" },
        { "& { A = //x\n    \"b\" } c", 1, 9, "'//' starts a comment" },
        { "& { A = //x }", 1, 9, "'//' starts a comment" },
        { "let x = 1\n& { A = x//y\n  } c", 2, 10, "'//' starts a comment" },
        { "& { A = \"b\"; //x\n    B = \"c\" } c", 1, 14, "'//' starts a comment" },
        { "& { A = \"b\" } //x\n    c", 1, 15, "'//' starts a comment" },
        { "& a (b) //x\n    c", 1, 9, "'//' starts a comment" },
        { "& a ...b //x\n    c", 1, 10, "'//' starts a comment" },
        { "& a <<< //x\n    c", 1, 5, "'<<<' is only available at the prompt" },
        { "& a (* c\n   d *) //x", 2, 9, "'//' starts a comment" },
        { "& a | (f) //*", 1, 11, "'//' starts a comment" },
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
        { "if x then & a\n  else\n    b", 2, 3, "'else' would be an argument" },
        { "if x then\n    & a\n      elif y then b", 3, 7, "'elif' would be an argument" },
        { "& a <>f", 1, 5, "'<>' has no meaning in a command" },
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

TEST_CASE("A stage below an arm that ends in no command is an error", "[frontend][parser][command]")
{
    constexpr auto Message = std::string_view { "an arm stands in the column of the other arms" };
    checkMistake(GENERATE_COPY(values<Mistake>({
        { "match x with\n| A -> f x\n    | sort\n| B -> & rm y", 3, 5, Message },
        { "match x with\n| A -> (& cat f)\n    | sort\n| B -> & rm y", 3, 5, Message },
        { "match x with\n| A -> & cat f |> g\n    | sort\n| B -> & rm y", 3, 5, Message },
        { "match x with\n| A ->\n    f x\n    | sort\n| B -> & rm y", 4, 5, Message },
        { "match x with\n| A -> & a\n  | B -> & rm y", 3, 7, "put '->' in quotes" },
        { "match x with\n| A -> b\n  | B -> c", 3, 3, Message },
        { "try a with\n| A -> b\n  | sort\n| B -> c", 3, 3, Message },
        { "match x with\n| A -> if p then a else & b\n    | sort\n| B -> c", 3, 5, Message },
        { "match x with\n| A -> for y in ys do & a\n    | sort\n| B -> c", 3, 5, Message },
        { "match x with\n| A -> (match y with\n | C -> c\n   | sort\n | D -> d)\n| B -> c", 4, 4, Message },
        // The patterns of one arm have to be told from stages, too.
        { "match x with | A -> & a\n    | sort\n  | B -> & rm y", 3, 3, Message },
        { "match x with\n| A -> cat f | sort\n| B -> & rm y", 2, 14, "only available at the prompt" },
    })));
}

TEST_CASE("Words that a shell would read differently are errors", "[frontend][parser][command]")
{
    constexpr auto Backslash = std::string_view { "a '\\' does not change what follows" };
    constexpr auto Quote = std::string_view { "quotes" };
    checkMistake(GENERATE_COPY(values<Mistake>({
        { "& rm a\\*", 1, 6, Backslash },
        { "& rm a\\n", 1, 6, Quote },
        { "& printf a\\nb", 1, 10, Backslash },
        { "& rm x\\{a,b}", 1, 6, Backslash },
        { "& rm --x=C:\\y", 1, 6, Backslash },
        { "& rm .\\x", 1, 6, Backslash },
        { "& rm ~\\x", 1, 6, Backslash },
        { "& rm \\\\*", 1, 6, Backslash },
        { "& rm \"a\"\\*", 1, 9, Backslash },
        { "& rm \"a\"C:\\*", 1, 9, Backslash },
        { "& rm .../x\\*", 1, 6, Backslash },
        { "& .\\x", 1, 3, Backslash },
        { "& a > x\\y", 1, 7, Backslash },
        { "& a | b x\\y", 1, 9, Backslash },
        { "& ls [a{b,c}]", 1, 6, "'[…]'" },
        { "& ls a{b[c,d}e]", 1, 6, "'[…]'" },
        { "& ls [a[b]", 1, 6, "'[…]'" },
        { "& ls [[]", 1, 6, "'[…]'" },
        { "& ls [][b]", 1, 6, "'[…]'" },
        { "& ls []{a,b]}", 1, 6, "'[…]'" },
        { "& ls []x/a]", 1, 11, "']' in quotes" },
        { "& ls []x a]", 1, 11, "']' in quotes" },
        { "& ls ~+", 1, 6, "home directory" },
        { "& ls ~-/x", 1, 6, "home directory" },
        { "& ls ~:", 1, 6, "home directory" },
        { "& ls ~1", 1, 6, "home directory" },
        { "& ls ~{a,b}", 1, 6, "home directory" },
        { "& make PREFIX=~/x", 1, 8, "home directory" },
        { "& make P=/x:~/x", 1, 8, "home directory" },
        { "& ls 'a'{~,b}", 1, 9, "home directory" },
    })));
}

TEST_CASE("A bracket around a command is no part of its words", "[frontend][parser][command]")
{
    constexpr auto Message = std::string_view { "of the command is still open" };
    checkMistake(GENERATE_COPY(values<Mistake>({
        { "$\"{& rm {\"a\",b}}\"", 1, 15, Message },
        { "[& ls [\"a\"]", 1, 11, Message },
        { "[& ls [\"a\"b]; c]", 1, 12, Message },
        { "{ a = & rm {'a',b} }", 1, 18, Message },
        { "[& ls {a]", 1, 9, Message },
        { "$\"{& ls [a}\"", 1, 11, Message },
        { "$\"{& rm {\"a\" b}}\"", 1, 15, Message },
        { "[& a > [\"a\"]", 1, 12, Message },
        { "[& a | b [\"a\"]", 1, 14, Message },
        { "& rm {\"a\",b}", 1, 12, Message },
        { "& rm {a$\"{b}\",c}", 1, 16, Message },
        { "$\"{f (g [& rm {\"a\",b}])}\"", 1, 21, Message },
    })));
}

TEST_CASE("A comma behind a command in brackets is an error", "[frontend][parser][command]")
{
    constexpr auto Message = std::string_view { "',' would be a part of the command" };
    checkMistake(GENERATE_COPY(values<Mistake>({
        { "(& a, 1)", 1, 5, Message },
        { "(& a b, 1)", 1, 7, Message },
        { "(& a \"b\", 1)", 1, 9, Message },
        { "(& a , 1)", 1, 6, Message },
        { "[& a, & b]", 1, 5, Message },
        { "{ x = & a, y = 1 }", 1, 10, Message },
        { "(& a > b, 1)", 1, 9, Message },
        { "f (match x with\n   | A -> & a, 1)", 2, 14, Message },
    })));
    CHECK(outcome("& a b, c") == "(command (run a b, c))");
    CHECK(outcome("(& a b,c)") == "(command (run a b,c))");
}

TEST_CASE("A path behind a redirect is no comment", "[frontend][parser][command]")
{
    auto const* const operation = GENERATE("<", ">", ">>", "2>", "2>>", "&>", "&>>", "2>&1 >");
    auto const* const below = GENERATE("\n    keep.txt", "\nkeep.txt", "");
    auto const start = std::format("& echo a {} ", operation);
    auto const source = std::format("{}//srv/out{}", start, below);
    checkMistake({ .source = source,
                   .line = 1,
                   .column = static_cast<uint32_t>(start.size()) + 1,
                   .message = "put a path that starts with it in quotes" });
}

TEST_CASE("A comment on a line of its own in a command needs a space", "[frontend][parser][command]")
{
    constexpr auto Path = std::string_view { "'//' starts a comment" };
    checkMistake(GENERATE_COPY(values<Mistake>({
        { "& cp a\n    //srv/x\n    b", 2, 5, Path },
        { "& cp a\n    //srv/x", 2, 5, Path },
        { "& cp a\n    //srv/x\nlet y = 1", 2, 5, Path },
        { "& cp a\n    // c\n    //*\n    b", 3, 5, Path },
        { "& cp a\n//b\n    //c\n    d", 3, 5, Path },
        { "& a |\n    //x\n    b", 2, 5, Path },
        { "& a >\n    //x\n    b", 2, 5, Path },
        { "let f () =\n    & a\n        //x\n    2", 3, 9, Path },
        { "& { A = \"b\"\n    //x\n    B = \"c\" } d", 2, 5, Path },
        { "(& a\n//x\n)", 2, 1, Path },
    })));
    auto const* const source = GENERATE("& a\n//x\n& b",
                                        "& a\n    // x\n    b",
                                        "& a\n    #x\n    b",
                                        "let f () =\n    & a\n    //x\n    & b",
                                        "let f () =\n    & a\n//x\nlet g = 1",
                                        "match x with\n| A -> & a\n//x\n| B -> & b",
                                        "match x with\n| A ->\n    & a\n    //x\n| B -> & b",
                                        "if a then\n    & b\n//x\nelse\n    & c",
                                        "& a (f\n    //x\n    1)");
    CAPTURE(source);
    CHECK(parsed(source).diagnostics.empty());
}

TEST_CASE("A set at the end of a command takes the bracket of the list", "[frontend][parser][command]")
{
    checkMistake(GENERATE(values<Mistake>({
        { "[& a x[]]", 1, 10, "the end of 'x[]]' was read as a set" },
        { "[& a x[!]]\nlet y = 1", 1, 11, "write a space in front of the last ']'" },
        { "[& a x[a]", 1, 10, "the elements of a list are separated by ';'" },
    })));
    CHECK(parsed("[& a x[] ]").diagnostics.empty());
    CHECK(parsed("[& a \"x[]\"]").diagnostics.empty());
}

TEST_CASE("The target of a redirect stands on the line of its operator", "[frontend][parser][command]")
{
    auto const* const operation = GENERATE("<", ">", ">>", "2>", "2>>", "&>", "&>>");
    auto const* const behind = GENERATE("\n    keep.txt",
                                        " \n    \"keep.txt\"",
                                        " #1\n    keep.txt",
                                        " # c\n    keep.txt",
                                        " // c\n    keep.txt",
                                        " (* c\n    *) keep.txt",
                                        " (* c *)\n    keep.txt",
                                        " #1\nkeep.txt",
                                        " #1",
                                        "");
    checkMistake({ .source = std::format("& echo a {}{}", operation, behind),
                   .line = 1,
                   .column = 10,
                   .message = "has no file behind it" });
    auto const result = parsed(std::format("& echo a {}{}", operation, behind));
    REQUIRE(result.diagnostics.size() == 1);
    CHECK(result.diagnostics.front().hint
          == "write the file on the same line, in quotes if its name starts with '#' or '//'");
    CHECK(parsed(std::format("& echo a {} (* c *) b\n    c", operation)).diagnostics.empty());
    CHECK(parsed(std::format("& echo a {} \"#1\"", operation)).diagnostics.empty());
}

TEST_CASE("The hint for a word in front of a backslash at the end of a line", "[frontend][parser][command]")
{
    checkMistake(GENERATE(values<Mistake>({
        { "& a $B\\", 1, 5, "for the environment (passed as one argument); leave the '\\' out, and indent" },
        { "& a x$B\\",
          1,
          6,
          "x{env \"B\" ?| \"default\"}\" for the environment; leave the '\\' out, and indent" },
        { "& $B\\", 1, 3, "\" for the environment; leave the '\\' out, and indent" },
        { "& a $(b)\\", 1, 5, "write ((& b)?) (passed as one argument); leave the '\\' out, and indent" },
        { "& a `b`\\", 1, 5, "write ((& b)?) (passed as one argument); leave the '\\' out, and indent" },
        { "& a it's\\", 1, 7, "write \"it's\"; leave the '\\' out, and indent" },
    })));
}

TEST_CASE("A comma behind a command in brackets is no part of a hint", "[frontend][parser][command]")
{
    checkMistake(GENERATE(values<Mistake>({
        { "(& a $B, 1)", 1, 6, "write (B) for a value of this file, or (env \"B\" ?| \"default\") for" },
        { "[& a $B, 1]", 1, 6, "write (B) for a value of this file, or (env \"B\" ?| \"default\") for" },
        { "[& a $B,]", 1, 6, "write (B) for a value of this file" },
        { "(& a x$B, 1)", 1, 7, "write $\"x{B}\" for a value" },
        { "(& a $(b), 1)", 1, 6, "write ((& b)?) (passed as one argument)" },
        { "(& a it's, 1)", 1, 8, "write \"it's\"" },
        { "(& a $B,c)", 1, 6, "write $\"{B},c\" for a value" },
        { "& a $B, c", 1, 5, "write $\"{B},\" for a value" },
    })));
}

TEST_CASE("The name of a program matches no files", "[frontend][parser][command]")
{
    checkMistake(GENERATE(values<Mistake>({
        { "& date?", 1, 3, "(& date)?" },
        { "& ,?", 1, 3, "write the name without patterns" },
        { "& !?", 1, 3, "write the name without patterns" },
        { "& a | b?", 1, 7, "'b?' cannot be the name of a program" },
        { "& *", 1, 3, "'*' cannot be the name of a program" },
        { "& x{a,b} c", 1, 3, "cannot be the name of a program" },
        { "& \"x\"* c", 1, 3, "cannot be the name of a program" },
        { "& ~bob/x", 1, 3, "cannot be the name of a program" },
        { "& ~", 1, 3, "cannot be the name of a program" },
    })));
}

TEST_CASE("The hint for a variable repeats its value", "[frontend][parser][command]")
{
    checkMistake(GENERATE(values<Mistake>({
        { "& A=\"x y\" b", 1, 3, "write & { A = \"x y\" } program" },
        { "& A='x y' b", 1, 3, "write & { A = 'x y' } program" },
        { "& A=x\\y b", 1, 3, "write & { A = 'x\\y' } program" },
        { "& A= b", 1, 3, "write & { A = \"\" } program" },
        { "& A=\"x\"y b", 1, 3, "write & { A = … } program" },
        { "& A=$B c", 1, 3, "& { A = $\"{env \"B\" ?| \"default\"}\" } program" },
        { "& A=(b) c", 1, 3, "write & { A = … } program" },
        { "& A=\"x", 1, 3, "write & { A = … } program" },
    })));
}

TEST_CASE("A hint can be pasted", "[frontend][parser][command]")
{
    checkMistake(GENERATE(values<Mistake>({
        // A home directory in a variable.
        { "& GOPATH=~/go go build",
          1,
          3,
          "write & { GOPATH = $\"{env \"HOME\" ?| \"default\"}/go\" } program" },
        { "& A=~ b", 1, 3, "write & { A = $\"{env \"HOME\" ?| \"default\"}\" } program" },
        { "& A=a:~/b c", 1, 3, "write & { A = $\"a:{env \"HOME\" ?| \"default\"}/b\" } program" },
        { "& A=a~b c", 1, 3, "write & { A = \"a~b\" } program" },
        { "& A=~bob/b c", 1, 3, "write & { A = … } program" },
        { "& A=$B/c d", 1, 3, "write & { A = $\"{env \"B\" ?| \"default\"}/c\" } program" },
        // Variables in arguments.
        { "& rm $HOME", 1, 6, "write (HOME) for a value of this file, or (env \"HOME\" ?| \"default\") for" },
        { "& a > $B", 1, 7, "(env \"B\" ?| \"default\")" },
        { "& $EDITOR x", 1, 3, "or $\"{env \"EDITOR\" ?| \"default\"}\" for the environment" },
        { "& docker run -v $PWD:/b img", 1, 17, "$\"{env \"PWD\" ?| \"default\"}:/b\"" },
        { "& make DESTDIR=$HOME install", 1, 16, "$\"DESTDIR={env \"HOME\" ?| \"default\"}\"" },
        { "& a ${B}/$C d", 1, 5, "$\"{env \"B\" ?| \"default\"}/{env \"C\" ?| \"default\"}\"" },
        { "& a ~/$B", 1, 7, "$\"{env \"HOME\" ?| \"default\"}/{env \"B\" ?| \"default\"}\"" },
        { "& a \"b c\"$D", 1, 10, "$\"b c{env \"D\" ?| \"default\"}\"" },
        { "& a $B/*.c", 1, 5, "or $\"{env \"B\" ?| \"default\"}/\"*.c for" },
        { "[& a $B]", 1, 6, "(env \"B\" ?| \"default\")" },
        { "let x = $HOME", 1, 9, "write HOME for a value of this file, or env \"HOME\" for" },
        // Commands in arguments and strings.
        { "& echo $(date)", 1, 8, "write ((& date)?)" },
        { "& echo `date`", 1, 8, "write ((& date)?)" },
        { "& echo a$(date)", 1, 9, "write $\"…{(& date)?}…\"" },
        { "& echo $(date).log", 1, 8, "write $\"…{(& date)?}…\"" },
        { "& $(date) a", 1, 3, "write $\"{(& date)?}\"" },
        { "& echo $(a && b)", 1, 8, "write ((& cmd)?)" },
        { "& echo \"$(a && b)\"", 1, 9, "write $\"…{(& cmd)?}…\"" },
        { "& echo $\"$(cat {f})\"", 1, 10, "write {(& cmd)?}, or" },
        { "& echo \"$(cat {f})\"", 1, 9, "write $\"…{(& cat {f})?}…\", or" },
        // The error for `${` comes before what stands between the braces is read.
        { "& a $\"${x:-y}\"", 1, 7, "'${…}' is not available in files" },
        { "& a $\"b ${x##*/}\"", 1, 9, "'${…}' is not available in files" },
        { "& a $\"${#x}\"", 1, 7, "'${…}' is not available in files" },
        { "& a $\"${x,,}\"", 1, 7, "'${…}' is not available in files" },
        // Words with a backslash.
        { "& echo a\\ b", 1, 8, "write \"a b\"" },
        { "& cd My\\ Own\\ Files", 1, 6, "write \"My Own Files\"" },
        { "& find . -name \\*.txt", 1, 16, "write \"*.txt\"" },
        { "& find . -exec rm {} \\;", 1, 22, "write \";\"" },
        { "& find . \\( -name a", 1, 10, "write \"(\"" },
        { "& gcc -DX=\\\"a\\\" a.c", 1, 7, "write '-DX=\"a\"'" },
        { "& printf %s\\\\n a", 1, 10, "write '%s\\n'" },
        { "& echo 'a'\\''b'", 1, 11, "write \"a'b\"" },
        { "& echo 'a b'\\''c d'", 1, 13, "write \"a b'c d\"" },
        { "& a > b\\ c", 1, 7, "write \"b c\"" },
        { "& a\\ b", 1, 3, "write \"a b\"" },
        { "& a b\\ *", 1, 5, "write \"b \"*" },
        { "& a b\\", 1, 5, "indent the next line to continue the command" },
        { "& a \\\n    b", 1, 5, "indent the next line to continue the command" },
        // Quotes.
        { "& echo it's", 1, 10, "write \"it's\"" },
        { "& echo it's done", 1, 10, "write \"it's\"" },
        { "& sort -t$'\\t' a", 1, 10, "write \"\\t\" instead of $'\\t'" },
        { "& a $'\\x41'", 1, 5, "" },
        // Syntax without a counterpart.
        { "& find . -exec rm {} ;", 1, 22, "write \";\"" },
        { "& kill -9 $$", 1, 11, "'jobs' shows the jobs" },
        { "& nohup a &", 1, 11, "files have no jobs in the background" },
    })));
}

TEST_CASE("There is no hint without a command to suggest", "[frontend][parser][command]")
{
    auto const source = GENERATE(as<std::string> {}, "& a $()", "& a ``", "& A=My\\ Dir b", "let x = $()");
    auto const result = parsed(source);
    CAPTURE(shown(result, source));
    REQUIRE(result.diagnostics.size() == 1);
    CHECK(result.diagnostics.front().hint.empty());
}

TEST_CASE("An empty command in a string is no hint", "[frontend][parser][command]")
{
    CHECK_THAT(outcome("& a \"$()\""), ContainsSubstring("fix: write \\$ for a dollar sign"));
    CHECK_THAT(outcome("& a \"``\""), ContainsSubstring("fix: write \\` for a backtick"));
    CHECK_THAT(outcome("& a $\"$()\""), ContainsSubstring("fix: write \\$ for a dollar sign"));
}

namespace
{

/// A command with a mistake, and all of its hint.
struct Advice
{
    std::string_view source;
    std::string_view hint;
};

/// Checks what the hint for the first error is, and that it can be pasted.
void checkAdvice(Advice const& advice)
{
    auto const result = parsed(advice.source);
    CAPTURE(shown(result, advice.source));
    REQUIRE(!result.diagnostics.empty());
    CHECK(result.diagnostics.front().hint == advice.hint);
    CHECK(brokenHints(result).empty());
    CHECK(isSound(result.file));
}

constexpr auto Continued =
    std::string_view { "leave the '\\' out, and indent the next line to continue the command" };
constexpr auto QuotePart = std::string_view {
    "put only the part with the '\\' in single quotes, since '~' and patterns are text there; in a path, '/' "
    "works on every system"
};

constexpr auto OneByOne = std::string_view {
    "write the arguments one by one, those with special characters in single quotes; no part of '{a,b}' and "
    "'[a-z]' can have quotes or a '\\'"
};

} // namespace

TEST_CASE("Only the part of a word that needs quotes gets them", "[frontend][parser][command]")
{
    // What stands behind the `write` is an argument with the same meaning.
    auto const [source, word] = GENERATE(table<std::string, std::string>({
        { "& rm -rf ~/it's", "~/\"it's\"" },
        { "& cp x ~/My\\ Files", "~/\"My Files\"" },
        { "& mkdir -p ~/a/My\\ Files/b", "~/a/\"My Files\"/b" },
        { "& rm My\\ Files/*.txt", "\"My Files\"/*.txt" },
        { "& rm ~/My\\ Files/*.txt", "~/\"My Files\"/*.txt" },
        { "& rm ~bob/My\\ Files", "~bob/\"My Files\"" },
        { "& echo it's*", "\"it's\"*" },
        { "& ls a\\ b*", "\"a b\"*" },
        { "& ls a\\ b?c", "\"a b\"?c" },
        { "& ls \"\"*\\ b", "*\" b\"" },
        { "& ls a\\ [a-z]", "\"a \"[a-z]" },
        { "& ls a\\ {b,c}", "\"a \"{b,c}" },
        { "& ls 'a'\\ 'b'/*", "\"a b\"/*" },
        { "& ls ~/a//b\\ c", "~/\"a//b c\"" },
        { "& ls .../b\\ *c", "\"...\"/\"b \"*c" },
        { "& ls a\\ {1..3}", "\"a \"{1..3}" },
        { "& ls a\\ {...}", "\"a {...}\"" },
        { "& ls a\\ {..b}", "\"a {..b}\"" },
        { "& ls a\\ {b..}", "\"a {b..}\"" },
        { "& ls a\\ [!b]", "\"a \"[!b]" },
        { "(& rm a\\ b})", "\"a b}\"" },
        { "& ls a\\ \\~b*", "\"a ~b\"*" },
        { "& ls ~\\ x", "\"~ x\"" },
        { "& ls a\\ {b}", "\"a {b}\"" },
        { "& ls a\\ {}", "\"a {}\"" },
        { "& rm a\\ b]", "\"a b]\"" },
        { "(& rm a\\ b])", "\"a b]\"" },
        { "[& rm a\\ b]", "\"a b\"" },
        { "& a --x=~\\ b", "\"--x=~ b\"" },
        { "& a b\\ \"\\$c \\\"d\"", "'b $c \"d'" },
        { "& a {b\\ c}", "\"{b c}\"" },
        { "& a {b\\,c}*", "\"{b,c}\"*" },
        { "& a {b\\}c}", "\"{b}c}\"" },
        { "(& a b\\ c, 1)", "\"b c\"" },
        { "[& a b\\ c, 1]", "\"b c\"" },
    }));
    if (!source.contains("--x=~"))
        checkAdvice({ .source = source, .hint = "write " + word });
    CAPTURE(source, outcome("& x " + word));
    CHECK(parsed("& x " + word).diagnostics.empty());
}

TEST_CASE("The hint for a word with a home directory in a value replaces it", "[frontend][parser][command]")
{
    checkAdvice(GENERATE(values<Advice>({
        { "& a X=~/b\\ c", "write $\"X={env \"HOME\" ?| \"default\"}/b c\"" },
        { "& a X=/b\\ c:~/d", "write $\"X=/b c:{env \"HOME\" ?| \"default\"}/d\"" },
        { "& a X=~/b\\ *", "write $\"X={env \"HOME\" ?| \"default\"}/b \"*" },
        { "& a X=~bob/b\\ c", QuotePart },
        { "& a X+=~/b\\ c", "write $\"X+={env \"HOME\" ?| \"default\"}/b c\"" },
        { "& a ~b\\ ob/$B/x",
          "write $\"~b ob/{B}/x\" for a value of this file, or $\"~b ob/{env \"B\" ?| \"default\"}/x\" for "
          "the environment" },
    })));
}

TEST_CASE("The general hint for a backslash never quotes what has a meaning", "[frontend][parser][command]")
{
    checkAdvice(GENERATE(values<Advice>({
        { "& rm ~\\x", QuotePart },
        { "& rm a\\n*", QuotePart },
        { "& rm a\\n$B", QuotePart },
        { "& rm {a\\ b,c}", OneByOne },
        { "& rm x{a,b\\,c}y", OneByOne },
        { "& rm {1..\\3}", OneByOne },
        { "& rm [a\\ ]*", OneByOne },
        { "& rm []\\~]*", OneByOne },
        { "& rm {a\\nb}*", QuotePart },
        { "& rm {a\\ b,c", QuotePart },
        { "& rm a\\n b*",
          "put the whole argument in single quotes, as in 'my file'; in a path, '/' works on every system" },
        { "& rm a\\~\\n",
          "put the whole argument in single quotes, as in 'my file'; in a path, '/' works on every system" },
        { "& a\\ b/*", QuotePart },
        { "& ~bob/a\\ b", QuotePart },
        { "& rm a\\ \"b\\n\"", QuotePart },
        { "& rm a\\ \"`b`\"", QuotePart },
        { "& rm a\\ \"$(b)\"", QuotePart },
    })));
}

TEST_CASE("A backslash at the end of a line continues the command", "[frontend][parser][command]")
{
    checkAdvice(GENERATE(values<Advice>({
        { "& a \\", Continued },
        { "& dir a\\", Continued },
        { "& a (b) \\", Continued },
        { "& echo a\\\\", "write 'a\\'" },
        { "& echo a\\ ", "write \"a \"" },
        { "& echo \\ ", "write \" \"" },
        { "& a b\\ c\\", "write \"b c\", and indent the next line to continue the command" },
        { "& a b\\\\\\", "write 'b\\', and indent the next line to continue the command" },
    })));
}

TEST_CASE("A reserved word is only the name of a variable of the environment", "[frontend][parser][command]")
{
    auto const name = std::string { GENERATE("type",
                                             "in",
                                             "match",
                                             "then",
                                             "of",
                                             "end",
                                             "true",
                                             "as",
                                             "return",
                                             "fun",
                                             "let",
                                             "with",
                                             "while",
                                             "_") };
    auto const value = "env \"" + name + R"(" ?| "default")";
    CAPTURE(name);
    // `end` is no word of the language.
    if (name != "end")
    {
        auto const alone = "write (" + value + ") for the environment (passed as one argument)";
        auto const joined = "write $\"{" + value + "}/b\" for the environment";
        auto const program = "write $\"{" + value + "}\" for the environment";
        auto const outside = "write env \"" + name + "\" for the environment";
        checkAdvice({ .source = "& a $" + name, .hint = alone });
        checkAdvice({ .source = "& a ${" + name + "}", .hint = alone });
        checkAdvice({ .source = "& a $" + name + "/b", .hint = joined });
        checkAdvice({ .source = "& $" + name, .hint = program });
        checkAdvice({ .source = "let x = $" + name, .hint = outside });
        CHECK_THAT(outcome("& a \"x$" + name + "\""), ContainsSubstring("use $\"x{" + value + "}\""));
        CHECK_THAT(outcome("& a $\"x$" + name + "\""), ContainsSubstring("write {" + value + "} for"));
        CHECK_THAT(outcome("& a $\"x${" + name + "}\""), ContainsSubstring("write {" + value + "} for"));
    }
    CHECK(brokenHints(parsed("& a $" + name)).empty());
    CHECK(brokenHints(parsed("& a $\"x${" + name + "}\"")).empty());
}

TEST_CASE("One reserved word in a word leaves only the environment", "[frontend][parser][command]")
{
    checkAdvice({ .source = "& a $B/$type",
                  .hint = "write $\"{env \"B\" ?| \"default\"}/{env \"type\" ?| \"default\"}\" for the "
                          "environment" });
}

TEST_CASE("The hint for a variable covers the whole word", "[frontend][parser][command]")
{
    // The form for a value of the file, and what stands for the environment there.
    auto const [source, word] = GENERATE(table<std::string, std::string>({
        { "& rm -rf $DIR\" old\"", "$\"{} old\"" },
        { "& rm -rf ${DIR}\" old\"/x", "$\"{} old/x\"" },
        { "& a $DIR' o{l}d'", "$\"{} o{{l}}d\"" },
        { "& a $DIR\\ old", "$\"{} old\"" },
        { "& a $DIR\"\"", "$\"{}\"" },
        { "& a $DIR]", "$\"{}]\"" },
        { "& a ${DIR}]", "$\"{}]\"" },
        { "(& a $DIR])", "$\"{}]\"" },
        { "[& a $DIR/x]", "$\"{}/x\"" },
        { "$\"{& a $DIR/x}\"", "$\"{}/x\"" },
        { "{ x = & a $DIR/x }", "$\"{}/x\"" },
        { "& a \"b c\"$DIR", "$\"b c{}\"" },
        { "& a \"b 'c\"$DIR\" e\"", "$\"b 'c{} e\"" },
        { "& a > \"b c\"$DIR/x", "$\"b c{}/x\"" },
        { "& a b\"c d\"$DIR/*.c", "$\"bc d{}/\"*.c" },
        { "& a ~bob/$DIR", "~bob/$\"{}\"" },
        { "& a ~/$DIR/*", "~/$\"{}/\"*" },
        { "& a $DIR#x", "$\"{}#x\"" },
        { "& a --p=~/$DIR", "$\"--p=~/{}\"" },
        { "& $DIR/x", "$\"{}/x\"" },
        { "& a/$DIR", "$\"a/{}\"" },
        { "& a/$DIR/*", "$\"…{}…\"" },
        { "& a b\\ $DIR", "$\"b {}\"" },
        { "& a b\\ \"$DIR\"", "$\"b {}\"" },
        // Not known: a pattern in the name of a program, a parenthesis, an end that is missing.
        { "& $DIR/*", "$\"…{}…\"" },
        { "& a (x)$DIR", "$\"…{}…\"" },
        { "& a $DIR(x)", "$\"…{}…\"" },
        { "& a | (x)$DIR", "$\"…{}…\"" },
        { "& a $DIR\" old", "$\"…{}…\"" },
        { "& a $DIR$(x)", "$\"…{}…\"" },
        { "& a ~bob$DIR", "$\"…{}…\"" },
        { "& a \"b\nc\"$DIR", "$\"…{}…\"" },
        { "& a ~+/$DIR", "$\"…{}…\"" },
    }));
    auto const with = [&](std::string_view value) {
        auto result = word;
        return result.replace(result.find("{}"), 2, value);
    };
    auto const hint = "write " + with("{DIR}") + " for a value of this file, or "
                      + with(R"({env "DIR" ?| "default"})") + " for the environment";
    if (!source.contains("~+"))
        checkAdvice({ .source = source, .hint = hint });
    CHECK(brokenHints(parsed(source)).empty());
}

TEST_CASE("Only an argument of its own is said to be passed as one", "[frontend][parser][command]")
{
    constexpr auto Variable = std::string_view {
        R"(write (B) for a value of this file, or (env "B" ?| "default") for the environment)"
    };
    auto const noted = std::string { Variable } + " (passed as one argument)";
    checkAdvice({ .source = "& a $B", .hint = noted });
    checkAdvice({ .source = "[& a ${B}]", .hint = noted });
    checkAdvice({ .source = "{ x = & a $B }", .hint = noted });
    checkAdvice({ .source = "$\"{& a $B}\"", .hint = noted });
    checkAdvice({ .source = "& a > $B", .hint = Variable });
    checkAdvice({ .source = "& kill $(pgrep x)", .hint = "write ((& pgrep x)?) (passed as one argument)" });
    checkAdvice({ .source = "& a `b`", .hint = "write ((& b)?) (passed as one argument)" });
    checkAdvice({ .source = "& a > $(b)", .hint = "write ((& b)?)" });
    checkAdvice({ .source = "& a 2>$(b)", .hint = "write ((& b)?)" });
    checkAdvice({ .source = "& a x$(b)", .hint = "write $\"…{(& b)?}…\"" });
    checkAdvice({ .source = "& a $(b)$(c)", .hint = "write $\"…{(& b)?}…\"" });
    checkAdvice({ .source = "& a $(b)(c)", .hint = "write $\"…{(& b)?}…\"" });
}

TEST_CASE("Hints repeat only short parts of the source", "[frontend][parser][command]")
{
    constexpr auto Most = std::size_t { 400 };
    auto const repeated = [](std::string_view text, std::size_t count) {
        auto result = std::string {};
        for ([[maybe_unused]] auto const index: std::views::iota(std::size_t { 0 }, count))
            result += text;
        return result;
    };
    auto const [start, part, end] = GENERATE(table<std::string, std::string, std::string>({
        { "& a ", "$B/", "" },
        { "& a ", "b\\ ", "" },
        { "& a ", "'b'\\ ", "" },
        { "& a $'", "\\t", "'" },
        { "& a ", "b", "'s" },
        { "& a ", "b", "$B" },
        { "& a $", "b", "" },
        { "& a ${", "b", "}" },
        { "& a ", " ", "$B" },
        { "& a \"$", "b", "\"" },
        { "& a $\"$", "b", "\"" },
        { "& a $\"${", "b", "}\"" },
        { "let x = $", "b", "" },
        { "& A=", "$B:~/", " c" },
        { "& A", "A", "=1 b" },
        { "& a", "a", "?" },
        { "& a $(", "b", ")" },
    }));
    auto const source = start + repeated(part, 1000) + end;
    auto const result = parsed(source);
    CAPTURE(start, part, end);
    REQUIRE(!result.diagnostics.empty());
    CHECK(result.diagnostics.front().hint.size() < Most);
    CHECK(brokenHints(result).empty());
    // Exactly the limit still fits.
    CHECK_THAT(outcome("& a " + std::string(58, 'b') + "\\ "), ContainsSubstring("write \"bbb"));
    CHECK_THAT(outcome("& a " + std::string(59, 'b') + "\\ "), ContainsSubstring("put the whole argument"));
    CHECK_THAT(outcome("& a $'" + std::string(57, 'b') + "'"), ContainsSubstring("write \"bbb"));
    CHECK(!outcome("& a $'" + std::string(58, 'b') + "'").contains("write \"bbb"));
}

TEST_CASE("The hint for a string of a shell shows all of it", "[frontend][parser][command]")
{
    checkAdvice(GENERATE(values<Advice>({
        { "& a $'a\\'b'", "write \"a'b\" instead of $'a\\'b'" },
        { "& a $'x y'/z", "write \"x y\" instead of $'x y'" },
        { "& a $'a\\\\'", "write 'a\\' instead of $'a\\\\'" },
    })));
    // In a shell, these stand for two characters or for something that is not known here.
    for (auto const* const source: { "& a $'\\$b'", "& a $'\\`b'", "& a $'\\x41'" })
        CHECK(!outcome(source).contains("instead of"));
}

TEST_CASE("A ';' ends the command that 'find' runs only once", "[frontend][parser][command]")
{
    constexpr auto Pass = std::string_view { "write \";\" to pass it to the program" };
    constexpr auto Separate =
        std::string_view { "write each command on a line of its own, or put it in parentheses" };
    checkAdvice(GENERATE_COPY(values<Advice>({
        { "& find . -exec rm {} ; ls", Pass },
        { "& find . -execdir rm {} ;", Pass },
        { "& find . -ok rm {} ;", Pass },
        { "& find . -okdir rm {} ;", Pass },
        { "& find . -exec rm {} \";\" -exec ls {} ;", Pass },
        { "& find . -exec a + ;", Pass },
        { "& find . -exec rm {} + ; ls", Separate },
        { "& find . -exec rm {} \";\" ; ls", Separate },
        { "& find . -exec rm {} ';' ; ls", Separate },
        { "& find . -exec a | b ; ls", Separate },
        { "& find . -name x ; ls", Separate },
    })));
}

TEST_CASE("A '&' at the end of a command is not text", "[frontend][parser][command]")
{
    constexpr auto NoJobs = std::string_view { "leave the '&' out; files have no jobs in the background" };
    constexpr auto Quote = std::string_view { "if it belongs to an argument, put the argument in quotes" };
    checkAdvice(GENERATE_COPY(values<Advice>({
        { "& nohup a &", NoJobs },
        { "& nohup a & # note", NoJobs },
        { "& nohup a & // note", NoJobs },
        { "& nohup a & (* note *)", NoJobs },
        { "(& nohup a &)", NoJobs },
        { "[& nohup a & ]", NoJobs },
        { "{ x = & a & }", NoJobs },
        { "& a & b", Quote },
        { "& a & ]", Quote },
        { "& a b&", Quote },
    })));
}

TEST_CASE("An apostrophe in a word", "[frontend][parser][command]")
{
    constexpr auto Unclosed = std::string_view {
        "add the closing quote; if this one is meant to close a string, its opening quote is missing"
    };
    checkAdvice(GENERATE_COPY(values<Advice>({
        { "& it's a", "write \"it's\"" },
        { "[& a it's]", "write \"it's\"" },
        { "& a > it's", "write \"it's\"" },
        // There is something else around it, or it is no apostrophe.
        { "& it's* a", Unclosed },
        { "& a 'q r''s", Unclosed },
        { "& a 'b''s", Unclosed },
        { "& a b'", Unclosed },
        { "& a 'bc\nd''s", Unclosed },
        { "& a \"b\"'s", Unclosed },
    })));
}
