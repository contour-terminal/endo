// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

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

constexpr auto Definitions =
    std::string_view { "let x = 6 ; let y = 2 ; let b = true ; let greet name = name" };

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
    for (auto const* const text: { "greet //b", "greet x //b", "x + 1 //c", "x + 1 //c\n//bin/ls a" })
    {
        CAPTURE(text);
        auto const read = readText(text);
        CHECK_FALSE(read.line.isIncomplete);
        CHECK_THAT(read.messages, ContainsSubstring("'//' starts a comment"));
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
