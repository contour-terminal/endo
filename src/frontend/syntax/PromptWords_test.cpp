// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <array>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/syntax/PromptLine.hpp>
#include <frontend/syntax/TestParser.hpp>
#include <frontend/syntax/TestWordScope.hpp>

using Catch::Matchers::ContainsSubstring;
using namespace endo::frontend;
using namespace endo::frontend::syntax;
using endo::frontend::syntax::testing::outcome;
using endo::frontend::syntax::testing::TestWordScope;

namespace
{

constexpr auto Definitions = std::string_view {
    "let x = 6 ; let y = 2 ; let b = true ; let now2 () = 3 ; let xs = [1; 2] ; let greet name = name"
};

/// A line that has been read, with what was reported.
struct Read
{
    ParsedLine line;
    std::string messages;
};

[[nodiscard]] Read readText(std::string_view text)
{
    auto diagnostics = Diagnostics { "" };
    auto line = parseLine(std::string { text }, TestWordScope { Definitions }, diagnostics);
    auto messages = std::string {};
    for (auto const& diagnostic: diagnostics.all())
        messages += formatDiagnostic(diagnostic, text);
    return { .line = std::move(line), .messages = std::move(messages) };
}

/// @return What print() makes of each part of a line, behind the messages if there are any.
[[nodiscard]] std::string typed(std::string_view text)
{
    auto const [line, messages] = readText(text);
    auto result = messages;
    for (auto const& part: line.parts)
    {
        CHECK((!messages.empty() || syntax::testing::isSound(part.file)));
        result += (result.empty() ? "" : " ; ") + print(part.file);
    }
    return result;
}

/// @return A text in which each `from` is `to`.
[[nodiscard]] std::string replaced(std::string text, std::string_view from, std::string_view to)
{
    auto position = text.find(from);
    while (position != std::string::npos)
    {
        text.replace(position, from.size(), to);
        position = text.find(from, position + to.size());
    }
    return text;
}

/// A typed line, and the same in a file.
struct SameCase
{
    std::string_view typed;
    std::string_view inFile;
};

/// Appends a word as it is written, without its quotes.
void addWord(std::vector<std::string>& words, CommandArgument const& argument)
{
    auto& word = words.emplace_back();
    for (auto const& part: argument.parts)
    {
        auto const* const string = part.value ? std::get_if<StringLit>(&part.value->node) : nullptr;
        word += string != nullptr ? string->value : part.text;
    }
}

/// @return The words of all commands of a line: programs, arguments and targets, `|` between stages and `;`
///         between parts. The messages instead if there are any.
[[nodiscard]] std::vector<std::string> wordsOf(std::string_view text)
{
    auto const [line, messages] = readText(text);
    if (!messages.empty())
        return { messages };
    auto words = std::vector<std::string> {};
    for (auto const& part: line.parts)
    {
        if (!words.empty())
            words.emplace_back(";");
        auto const* const statement = std::get_if<ExprStmt>(&part.file.statements.at(0)->node);
        auto const* const command =
            statement != nullptr ? std::get_if<CommandExpr>(&statement->expr->node) : nullptr;
        if (command == nullptr)
        {
            words.emplace_back("(no command)");
            continue;
        }
        for (auto const& stage: command->stages)
        {
            if (&stage != &command->stages.front())
                words.emplace_back("|");
            auto const& program = std::get<ProgramStage>(stage);
            addWord(words, program.program);
            for (auto const& argument: program.arguments)
                addWord(words, argument);
            for (auto const& redirect: program.redirects)
                if (redirect.target)
                    addWord(words, *redirect.target);
        }
    }
    return words;
}

using Words = std::vector<std::string>;

} // namespace

TEST_CASE("PromptWords: '//' in front of a word starts no comment", "[frontend][prompt][calls]")
{
    CHECK(wordsOf("echo a //b") == Words { "echo", "a", "//b" });
    CHECK(wordsOf("& echo a //b c") == Words { "echo", "a", "//b", "c" });
    CHECK(wordsOf("make //x && echo a") == Words { "make", "//x", ";", "echo", "a" });
    CHECK(wordsOf("rm a //b; echo c") == Words { "rm", "a", "//b", ";", "echo", "c" });
    CHECK(wordsOf("rm 'a' //b") == Words { "rm", "a", "//b" });
    CHECK(wordsOf("rm \"a\" //b") == Words { "rm", "a", "//b" });
    CHECK(wordsOf("echo a > //b c") == Words { "echo", "a", "c", "//b" });
    CHECK(wordsOf("echo a >//b //c") == Words { "echo", "a", "//c", "//b" });
    CHECK(wordsOf("cat < //b //c") == Words { "cat", "//c", "//b" });
    CHECK(wordsOf("make 2>&1 //b") == Words { "make", "//b" });
    CHECK(wordsOf("echo a | //bin/cat //b") == Words { "echo", "a", "|", "//bin/cat", "//b" });
    CHECK(wordsOf("echo a |\n//bin/cat") == Words { "echo", "a", "|", "//bin/cat" });
    CHECK(wordsOf("echo //\"b c\"") == Words { "echo", "//b c" });
    CHECK(wordsOf("echo ///") == Words { "echo", "///" });
    CHECK(wordsOf("cd //") == Words { "cd", "//" });
    CHECK(wordsOf("find // -name x") == Words { "find", "//", "-name", "x" });
    CHECK(wordsOf("echo a // b") == Words { "echo", "a", "//", "b" });
    CHECK(wordsOf("echo a // ; echo b") == Words { "echo", "a", "//", ";", "echo", "b" });
    CHECK(wordsOf("echo a > // b") == Words { "echo", "a", "b", "//" });
    CHECK(wordsOf("echo a //\necho b") == Words { "echo", "a", "//", ";", "echo", "b" });
    CHECK(wordsOf("ls // a") == Words { "ls", "//", "a" });
    CHECK(wordsOf("echo a | cat // b") == Words { "echo", "a", "|", "cat", "//", "b" });
    CHECK(readText("ls //server/share").messages.empty());
}

TEST_CASE("PromptWords: '//' at the start of a part is a program", "[frontend][prompt][calls]")
{
    CHECK(wordsOf("//bin/ls") == Words { "//bin/ls" });
    CHECK(wordsOf("//bin/ls -l a") == Words { "//bin/ls", "-l", "a" });
    CHECK(wordsOf("& //bin/ls a") == Words { "//bin/ls", "a" });
    CHECK(wordsOf("echo a\n//bin/ls b") == Words { "echo", "a", ";", "//bin/ls", "b" });
    CHECK(wordsOf("echo a; //bin/ls b") == Words { "echo", "a", ";", "//bin/ls", "b" });
    CHECK(wordsOf("echo a && //bin/ls b") == Words { "echo", "a", ";", "//bin/ls", "b" });
    CHECK(wordsOf("x\n//bin/ls b") == Words { "(no command)", ";", "//bin/ls", "b" });
    CHECK(wordsOf("echo a; // b") == Words { "echo", "a" });
    CHECK(wordsOf("echo a && // b\necho c") == Words { "echo", "a", ";", "echo", "c" });
    CHECK(wordsOf("x + 1 // c\n//bin/ls // a") == Words { "(no command)", ";", "//bin/ls", "//", "a" });
    CHECK(wordsOf("b && //bin/ls a") == Words { "(no command)", ";", "//bin/ls", "a" });
    CHECK(wordsOf("b && //bin/ls a\ny > 1")
          == Words { "(no command)", ";", "//bin/ls", "a", ";", "(no command)" });
    CHECK(wordsOf("b &&\n//bin/ls a\ny > 1")
          == Words { "(no command)", ";", "//bin/ls", "a", ";", "(no command)" });
    CHECK(wordsOf("x + 1 // c\n//bin/ls a") == Words { "(no command)", ";", "//bin/ls", "a" });
    CHECK(wordsOf("x + 1 (* c *)\n//bin/ls a") == Words { "(no command)", ";", "//bin/ls", "a" });
    CHECK(wordsOf("# a\n(* b *) //bin/ls b") == Words { "//bin/ls", "b" });
}

TEST_CASE("PromptWords: what is a comment", "[frontend][prompt][calls]")
{
    CHECK(wordsOf("echo a # b") == Words { "echo", "a" });
    CHECK(wordsOf("echo a#b") == Words { "echo", "a#b" });
    CHECK(wordsOf("echo a//") == Words { "echo", "a//" });
    CHECK(wordsOf("echo a |\n// b\ncat") == Words { "echo", "a", "|", "cat" });
    CHECK(wordsOf("echo a\n// b\n| cat") == Words { "echo", "a", "|", "cat" });
    CHECK(wordsOf("(* a *) echo b") == Words { "echo", "b" });
    CHECK(wordsOf("echo a\n(* b *) echo c") == Words { "echo", "a", ";", "echo", "c" });
    CHECK(wordsOf("echo a; (* b *) echo c") == Words { "echo", "a", ";", "echo", "c" });
    CHECK(wordsOf("echo a\n(* b *)\n| cat") == Words { "echo", "a", "|", "cat" });
    CHECK(wordsOf("ls src\n(* b *)\n# c\n| cat") == Words { "ls", "src", "|", "cat" });
    CHECK(wordsOf("echo a |\n(* b *)\ncat") == Words { "echo", "a", "|", "cat" });
    CHECK(wordsOf("echo a\n// b\necho c") == Words { "echo", "a", ";", "echo", "c" });
    CHECK(wordsOf("// a").empty());
    CHECK(wordsOf("//").empty());
    CHECK(wordsOf("x + 1 // a") == Words { "(no command)" });
    CHECK(wordsOf("b && // a\ny > 1") == Words { "(no command)" });
    CHECK_THAT(readText("x // a").messages, ContainsSubstring("& x // a"));
}

TEST_CASE("PromptWords: a path behind an expression does not disappear", "[frontend][prompt][calls]")
{
    for (auto const* const text: { "greet //b",
                                   "greet x //b",
                                   "x + 1 //c",
                                   "x + 1 //c\n//bin/ls a",
                                   "let a = greet //b",
                                   "let a = greet x //b; x",
                                   "x <- greet y //b",
                                   "if b then greet x //b",
                                   "if b then greet x //b\nelse greet y",
                                   "let f x =\n    greet x //b\n    x" })
    {
        CAPTURE(text);
        auto const read = readText(text);
        CHECK_FALSE(read.line.isIncomplete);
        CHECK_THAT(read.messages, ContainsSubstring("'//' starts a comment"));
    }
    for (auto const* const text:
         { "let a = greet x // b", "let f x =\n    //b\n    x", "let f () = & cat a //b" })
    {
        CAPTURE(text);
        CHECK(readText(text).messages.empty());
    }
}

TEST_CASE("PromptWords: '(*' in a command is no comment", "[frontend][prompt][calls]")
{
    for (auto const* const text: { "rm a (*b*)",
                                   "git add (*foo*)",
                                   "ls (*foo*)",
                                   "ls (*.c|*.h)",
                                   "echo (* a",
                                   "echo a > (*b*) c",
                                   "echo a >(*b*) c",
                                   "echo a(*b*)",
                                   "echo 'a'(*b*)",
                                   "echo a | (*b*) cat",
                                   "echo ...(*b*)",
                                   "& (*b*) echo a",
                                   "let f () = & rm a (*b*)",
                                   "rm a (*b\nc*)" })
    {
        CAPTURE(text);
        auto const read = readText(text);
        CHECK_FALSE(read.messages.empty());
        CHECK_FALSE(read.line.isIncomplete);
    }
    CHECK_THAT(readText("rm a (*b*)").messages, ContainsSubstring("put the text in quotes"));
}

TEST_CASE("PromptWords: files keep their comments", "[frontend][prompt][calls]")
{
    CHECK_THAT(outcome("& echo a //b/c"), ContainsSubstring("'//' starts a comment"));
    CHECK(outcome("& echo a // b") == outcome("& echo a"));
    CHECK(outcome("& echo a (*b*) c") == outcome("& echo a c"));
    CHECK(outcome("& echo a (* b *)") == outcome("& echo a"));
}

TEST_CASE("PromptWords: odd characters reach the program as they are written", "[frontend][prompt][calls]")
{
    CHECK(wordsOf("git show HEAD~1:a.cpp") == Words { "git", "show", "HEAD~1:a.cpp" });
    CHECK(wordsOf("git stash drop stash@{0}") == Words { "git", "stash", "drop", "stash@{0}" });
    CHECK(wordsOf("chmod +x f") == Words { "chmod", "+x", "f" });
    CHECK(wordsOf("dd if=a of=b") == Words { "dd", "if=a", "of=b" });
    CHECK(wordsOf("kill %1") == Words { "kill", "%1" });
    CHECK(wordsOf("grep -v '^#' f") == Words { "grep", "-v", "^#", "f" });
    CHECK(wordsOf("echo http://a/b") == Words { "echo", "http://a/b" });
}

TEST_CASE("PromptWords: a backslash in double quotes", "[frontend][prompt][calls]")
{
    CHECK(wordsOf(R"(echo "a\nb")") == Words { "echo", R"(a\nb)" });
    CHECK(wordsOf(R"(grep "\.c" f)") == Words { "grep", R"(\.c)", "f" });
    CHECK(wordsOf(R"(& grep "\.c" f)") == Words { "grep", R"(\.c)", "f" });
    CHECK(wordsOf(R"(echo "a\"b" c)") == Words { "echo", R"(a"b)", "c" });
    CHECK(wordsOf(R"(echo "a\\b" c)") == Words { "echo", R"(a\b)", "c" });
    CHECK(wordsOf(R"(echo "\\" c)") == Words { "echo", "\\", "c" });
    CHECK(wordsOf(R"(echo "\$HOME \`")") == Words { "echo", "$HOME `" });
    CHECK(wordsOf(R"(echo "\u{41}")") == Words { "echo", R"(\u{41})" });
    CHECK(wordsOf("echo \"a\\\nb\"") == Words { "echo", "ab" });
    CHECK(wordsOf("echo \"a\nb\" c\necho d") == Words { "echo", "a\nb", "c", ";", "echo", "d" });
    CHECK(wordsOf(R"(echo "")") == Words { "echo", "" });
    CHECK(wordsOf(R"(echo "a"b'c'"d" > "e f")") == Words { "echo", "abcd", "e f" });
    CHECK(wordsOf(R"("/opt/my app/run" --all)") == Words { "/opt/my app/run", "--all" });
    CHECK(wordsOf(R"(echo "# (* // ; | {a,b} *" b)") == Words { "echo", "# (* // ; | {a,b} *", "b" });
    CHECK(wordsOf(R"(echo "a";echo "b"|cat)") == Words { "echo", "a", ";", "echo", "b", "|", "cat" });
    CHECK(wordsOf(R"(grep "a$" f)") == Words { "grep", "a$", "f" });
    CHECK(wordsOf(R"(echo "5 $ {a}")") == Words { "echo", "5 $ {a}" });
    CHECK(wordsOf("echo \"\xc3\xa4\" b") == Words { "echo", "\xc3\xa4", "b" });
    CHECK_THAT(readText("echo \"a\xff\"").messages, ContainsSubstring("not valid UTF-8"));
}

TEST_CASE("PromptWords: where a string in a command stands", "[frontend][prompt][calls]")
{
    auto const read = readText("echo \"\xc3\xa4\nb\" c");
    REQUIRE(read.line.parts.size() == 1);
    auto const& command =
        std::get<CommandExpr>(std::get<ExprStmt>(read.line.parts[0].file.statements.at(0)->node).expr->node);
    auto const& arguments = std::get<ProgramStage>(command.stages.at(0)).arguments;
    REQUIRE(arguments.size() == 2);
    CHECK(arguments[0].range == SourceRange { .line = 1, .column = 6, .endLine = 2, .endColumn = 3 });
    CHECK(arguments[0].parts.at(0).value->range == arguments[0].range);
    CHECK(arguments[1].range == SourceRange { .line = 2, .column = 4, .endLine = 2, .endColumn = 5 });
}

TEST_CASE("PromptWords: a string in a command that is not closed", "[frontend][prompt][calls]")
{
    for (auto const* const text:
         { "echo \"a", R"(echo "a\")", "echo \"a\nb", R"x(echo "$(cat "a")x", R"x(echo "$(cat ")")x" })
    {
        CAPTURE(text);
        auto const read = readText(text);
        CHECK(read.line.isIncomplete);
        CHECK_THAT(read.messages, ContainsSubstring("not closed"));
    }
}

TEST_CASE("PromptWords: what a string cannot replace yet is an error", "[frontend][prompt][calls]")
{
    for (auto const* const text: { R"(echo "$HOME")",
                                   R"(echo "${HOME}")",
                                   R"(echo "$?")",
                                   R"(echo "$1")",
                                   R"x(echo "$(git log "a b")")x",
                                   R"(echo "`date`")" })
    {
        CAPTURE(text);
        auto const read = readText(text);
        CHECK_FALSE(read.line.isIncomplete);
        CHECK_THAT(read.messages, ContainsSubstring("in a string is not supported yet"));
    }
    CHECK(readText("echo a | \"$(b \"c; d\")\"; echo e").line.parts.size() == 1);
}

TEST_CASE("PromptWords: calls that nothing marks", "[frontend][prompt][calls]")
{
    constexpr auto Cases = std::to_array<SameCase>({
        { .typed = "now2", .inFile = "now2 ()" },
        { .typed = "now2 # a", .inFile = "now2 ()" },
        { .typed = "now2 |> println", .inFile = "now2 () |> println" },
        { .typed = "now2\n|> println", .inFile = "now2 () |> println" },
        { .typed = "cat a |> length", .inFile = "(& cat a)? |> length" },
        { .typed = "cat a\n  |> length", .inFile = "(& cat a)? |> length" },
        { .typed = "cat a |>\nlength", .inFile = "(& cat a)? |> length" },
        { .typed = "cat a | sort |> lines |> length", .inFile = "(& cat a | sort)? |> lines |> length" },
        { .typed = "cat a | (length) |> println", .inFile = "(& cat a | (length))? |> println" },
        { .typed = "& cat a |> length", .inFile = "(& cat a)? |> length" },
        { .typed = "& { A = \"1\" } cat a |> length", .inFile = "(& { A = \"1\" } cat a)? |> length" },
        { .typed = "cat a |> length > 3 && x > 3", .inFile = "(& cat a)? |> length > 3 && x > 3" },
        { .typed = "cat a |> lines |> map _.size", .inFile = "(& cat a)? |> lines |> map _.size" },
        { .typed = "cat \"a\" |> greet x", .inFile = "(& cat \"a\")? |> greet x" },
        { .typed = "ls", .inFile = "ls \".\"" },
        { .typed = "ls //", .inFile = "ls \"//\"" },
        { .typed = "ls # a", .inFile = "ls \".\"" },
        { .typed = "ls src", .inFile = "ls \"src\"" },
        { .typed = "ls 'my dir'", .inFile = "ls \"my dir\"" },
        { .typed = "ls //server/share", .inFile = "ls \"//server/share\"" },
        { .typed = "ps", .inFile = "ps ()" },
        { .typed = "ls |> length", .inFile = "(ls \".\")? |> length" },
        { .typed = "ls src |> length", .inFile = "(ls \"src\")? |> length" },
        { .typed = "ls\n|> length", .inFile = "(ls \".\")? |> length" },
        { .typed = "ps |> length", .inFile = "ps () |> length" },
        { .typed = "ls src test", .inFile = "& ls src test" },
        { .typed = "ls | cat |> length", .inFile = "(& ls | cat)? |> length" },
        { .typed = "ls\"a\"", .inFile = "& ls\"a\"" },
        { .typed = "& ls", .inFile = "& ls" },
    });
    for (auto const& [line, inFile]: Cases)
    {
        CAPTURE(line);
        CHECK(typed(line) == outcome(inFile));
    }
}

TEST_CASE("PromptWords: calls and commands divide a line", "[frontend][prompt][calls]")
{
    CHECK(typed("now2 && echo a") == outcome("now2 ()") + " ; " + outcome("& echo a"));
    CHECK(typed("x > 3 && now2") == outcome("x > 3") + " ; " + outcome("now2 ()"));
    CHECK(typed("make && now2 || now2")
          == outcome("& make") + " ; " + outcome("now2 ()") + " ; " + outcome("now2 ()"));
    CHECK(typed("ls && x") == outcome("ls \".\"") + " ; " + outcome("x"));
    CHECK(typed("ls |> length; echo a") == outcome("(ls \".\")? |> length") + " ; " + outcome("& echo a"));
    CHECK(typed("cat a |> length && echo a")
          == outcome("(& cat a)? |> length") + " ; " + outcome("& echo a"));
    CHECK(typed("make && cat a |> length > 3 && b || now2")
          == outcome("& make") + " ; " + outcome("(& cat a)? |> length > 3") + " ; " + outcome("b") + " ; "
                 + outcome("now2 ()"));
    CHECK(readText("cat a |>").line.isIncomplete);
    CHECK(readText("ls |>").line.isIncomplete);
}

TEST_CASE("PromptWords: in bodies and brackets, '|>' is that of files", "[frontend][prompt][calls]")
{
    for (auto const* const text: { "let f () = & cat a |> length", "(& cat a |> length)" })
    {
        CAPTURE(text);
        CHECK(typed(text) == outcome(text));
    }
}

TEST_CASE("PromptWords: 'ls' with a home directory", "[frontend][prompt][calls]")
{
    CHECK_THAT(typed("ls ~/x"), ContainsSubstring("Command.home"));
    CHECK_THAT(typed("ls ~/x"), ContainsSubstring("/x"));
    CHECK_THAT(typed("ls ~ada |> length"), ContainsSubstring("\"ada\""));
    CHECK(typed("ls '~'") == outcome("ls \"~\""));
    CHECK(typed("ls ~\"a\"") == typed("ls ~'a'"));
}

TEST_CASE("PromptWords: 'ls' takes what is quoted or a value as a name", "[frontend][prompt][calls]")
{
    struct Case
    {
        std::string_view typed;
        std::string_view operand; ///< The same operand in a file.
    };

    // The function reads '*', '?' and '[' as a pattern.
    for (auto const& [text, operand]: std::to_array<Case>({
             { .typed = "ls \"a*b\"", .operand = "\"a*b\"" },
             { .typed = "ls \"photos [2024]\"", .operand = "\"photos [2024]\"" },
             { .typed = "ls 'a?'", .operand = "\"a?\"" },
             { .typed = "ls (greet \"a\")", .operand = "(greet \"a\")" },
             { .typed = "ls $\"a{x}\"", .operand = "$\"a{x}\"" },
         }))
    {
        CAPTURE(text);
        auto const expected = outcome("ls (quoteIt " + std::string { operand } + ")");
        CHECK(replaced(typed(text), "Command.quote", "quoteIt") == expected);
        CHECK_THAT(typed(std::string { text } + " |> length"), ContainsSubstring("Command.quote"));
    }
    CHECK_THAT(typed("ls ~/x"), ContainsSubstring("Command.quote"));
}

TEST_CASE("PromptWords: 'ls' in front of '|>' takes one folder", "[frontend][prompt][calls]")
{
    for (auto const* const text:
         { "ls a b |> length", "ls *.c |> length", "ls > f |> length", "ls ...xs |> length" })
    {
        CAPTURE(text);
        auto const read = readText(text);
        CHECK_THAT(read.messages, ContainsSubstring("takes one folder"));
        CHECK_THAT(read.messages, ContainsSubstring("(& ls "));
    }
}

TEST_CASE("PromptWords: a list as the value of a name", "[frontend][prompt][calls]")
{
    struct Case
    {
        std::string_view text;
        std::string_view hint;
    };

    for (auto const& [text, hint]: std::to_array<Case>({
             { .text = "let files = ls", .hint = "let files = (ls \".\")?" },
             { .text = "let files = ls; echo a", .hint = "let files = (ls \".\")?" },
             { .text = "let files = ls src", .hint = "let files = (ls \"src\")?" },
             { .text = "let files = ls 'my dir'", .hint = "let files = (ls 'my dir')?" },
             { .text = "let files = ls \"src\"",
               .hint =
                   R"x(let files = (ls "src")? for the list, or let files = (ls "src") for the result)x" },
             { .text = "let files = ls (s)",
               .hint = "let files = (ls (s))? for the list, or let files = (ls (s)) for the result" },
             { .text = "let files = ls \"a [1]\"", .hint = "let files = (ls (Command.quote \"a [1]\"))?" },
             { .text = "let a = ls | wc -l", .hint = "let a = (& ls | wc -l)?" },
             { .text = "let a = sort b | wc -l", .hint = "let a = (& sort b | wc -l)?" },
             { .text = "let a = ls | wc -l |> length", .hint = "let a = (& ls | wc -l)? |> length" },
             { .text = "let a =\n    ls", .hint = "(ls \".\")? for the list" },
             { .text = "let a =\n    let b = 1\n    ls", .hint = "(ls \".\")? for the list" },
             { .text = "let a = if b then ls else ls", .hint = "(ls \".\")? for the list" },
             { .text = "let a =\n    ps", .hint = "ps ()" },
             { .text = "let f () = ls", .hint = "ls \".\"" },
             { .text = "let f () = ps", .hint = "ps ()" },
             { .text = "let f () =\n    & cd a\n    ls", .hint = "ls \".\"" },
             { .text = "let rec f x = ls", .hint = "ls \".\"" },
             { .text = "let ls () = ls", .hint = "ls \".\"" },
             { .text = "let f = fun () -> ls", .hint = "ls \".\"" },
             { .text = "let p = ps", .hint = "let p = (ps ())" },
             { .text = "let n = ls |> length", .hint = "let n = (ls \".\")? |> length" },
             { .text = "let n = ps |> length", .hint = "let n = (ps ()) |> length" },
             { .text = "let files = ls ~/x", .hint = "let files = (ls folder)?" },
             { .text = "let n = cat a.txt |> length", .hint = "let n = (& cat a.txt)? |> length" },
         }))
    {
        CAPTURE(text);
        CHECK_THAT(readText(text).messages, ContainsSubstring("write " + std::string { hint }));
    }
    CHECK(readText("let files = (ls \"src\")?").messages.empty());
    CHECK(readText("let p = (ps ())").messages.empty());
    for (auto const* const text: { "let f () = ls \".\"",
                                   "let f ls = ls",
                                   "let f = fun folder -> ls folder",
                                   "let f () =\n    let ls = 1\n    ls",
                                   "let rec ls x = ls",
                                   "let a = now2",
                                   "let f () = now2",
                                   "let files = (ls \"src\")" })
    {
        CAPTURE(text);
        CHECK(readText(text).messages.empty());
    }
    // A function of the user with this name is a function like any other.
    auto diagnostics = Diagnostics { "" };
    CHECK(parseLine("let f () = ls", TestWordScope { "let ls folder = folder" }, diagnostics).parts.size()
          == 1);
    CHECK(diagnostics.all().empty());
}
