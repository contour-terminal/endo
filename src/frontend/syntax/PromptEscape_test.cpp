// SPDX-License-Identifier: Apache-2.0
// `\` and `>&2` in the commands of the prompt.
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

/// A line that has been read, with what was reported.
struct Read
{
    ParsedLine line;
    std::string messages;
};

[[nodiscard]] Read readText(std::string_view text)
{
    auto diagnostics = Diagnostics { "" };
    auto line = parseLine(std::string { text }, TestWordScope { "let x = 6 ; let f () = 3" }, diagnostics);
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

/// @return The programs and arguments of a line that is one command, with `<` and `>` around the parts of
///         words that match files or stand for several words. The messages instead if there are any.
[[nodiscard]] std::vector<std::string> wordsOf(std::string_view text)
{
    auto const [line, messages] = readText(text);
    if (!messages.empty())
        return { messages };
    REQUIRE(line.parts.size() == 1);
    CHECK(syntax::testing::isSound(line.parts.front().file));
    auto const* const statement = std::get_if<ExprStmt>(&line.parts.front().file.statements.at(0)->node);
    auto const* const command =
        statement != nullptr ? std::get_if<CommandExpr>(&statement->expr->node) : nullptr;
    if (command == nullptr)
        return { "(no command)" };
    auto words = std::vector<std::string> {};
    auto const add = [&](CommandArgument const& argument) {
        auto& word = words.emplace_back();
        for (auto const& part: argument.parts)
        {
            auto const* const string = part.value ? std::get_if<StringLit>(&part.value->node) : nullptr;
            auto const isSpecial = part.kind == WordPartKind::Glob || part.kind == WordPartKind::Braces
                                   || part.kind == WordPartKind::Home;
            if (isSpecial)
                word += "<" + part.text + ">";
            else
                word += string != nullptr ? string->value : part.text;
        }
    };
    for (auto const& stage: command->stages)
    {
        auto const& program = std::get<ProgramStage>(stage);
        add(program.program);
        for (auto const& argument: program.arguments)
            add(argument);
        for (auto const& redirect: program.redirects)
            if (redirect.target)
                add(*redirect.target);
    }
    return words;
}

using Words = std::vector<std::string>;

} // namespace

TEST_CASE("PromptEscape: a backslash makes plain text of a character", "[frontend][prompt][escape]")
{
    CHECK(wordsOf(R"(cat My\ Files/a.txt)") == Words { "cat", "My Files/a.txt" });
    CHECK(wordsOf(R"(find . -name \*.cpp -exec rm {} \;)")
          == Words { "find", ".", "-name", "*.cpp", "-exec", "rm", "{}", ";" });
    CHECK(wordsOf(R"(find . \( -name a -o -name b \) -print)")
          == Words { "find", ".", "(", "-name", "a", "-o", "-name", "b", ")", "-print" });
    CHECK(wordsOf(R"(echo \$HOME a\$ \`b\`)") == Words { "echo", "$HOME", "a$", "`b`" });
    CHECK(wordsOf(R"(echo It\'s \"a b\")") == Words { "echo", "It's", "\"a", "b\"" });
    CHECK(wordsOf(R"(echo a\\b \\n \\)") == Words { "echo", R"(a\b)", R"(\n)", "\\" });
    CHECK(wordsOf(R"(echo a\&b \|\| \> \<)") == Words { "echo", "a&b", "||", ">", "<" });
    CHECK(wordsOf(R"(echo \#a \~/b \~ \-c)") == Words { "echo", "#a", "~/b", "~", "-c" });
    CHECK(wordsOf(R"(echo \  a)") == Words { "echo", " ", "a" });
    CHECK(wordsOf(R"(echo "a"\ b\ 'c')") == Words { "echo", "a b c" });
    CHECK(wordsOf(R"(echo a > b\ c)") == Words { "echo", "a", "b c" });
    CHECK(wordsOf(R"(& cat My\ Files)") == Words { "cat", "My Files" });
    CHECK(wordsOf(R"(/opt/my\ app/run a)") == Words { "/opt/my app/run", "a" });
}

TEST_CASE("PromptEscape: each character with a meaning can lose it", "[frontend][prompt][escape]")
{
    for (auto const character: std::string_view { " *?[]{}$\"'#&|;<>()\\`~" })
    {
        CAPTURE(character);
        auto const plain = std::string { character };
        CHECK(wordsOf("echo a\\" + plain + "b c") == Words { "echo", "a" + plain + "b", "c" });
        CHECK(wordsOf("echo \\" + plain + " c") == Words { "echo", plain, "c" });
        CHECK(wordsOf("echo a\\" + plain) == Words { "echo", "a" + plain });
    }
    CHECK(wordsOf(R"(echo a\ b\*c)") == Words { "echo", "a b*c" });
}

TEST_CASE("PromptEscape: what stands beside a backslash keeps its meaning", "[frontend][prompt][escape]")
{
    CHECK(wordsOf(R"(rm My\ */*.{c,h})") == Words { "rm", "My <*>/<*>.<{c,h}>" });
    CHECK(wordsOf(R"(rm ~/a\ b?)") == Words { "rm", "<>/a b<?>" });
    CHECK(wordsOf(R"(rm \*\[a] \{a,b\} \{a,b} [\])") == Words { "rm", "*[a]", "{a,b}", "{a,b}", "[]" });
    CHECK(wordsOf(R"(a\;b)") == Words { "a;b" });
    CHECK(readText(R"(echo a\;b; echo c)").line.parts.size() == 2);
    CHECK_THAT(typed(R"(echo a\ $HOME)"), ContainsSubstring("env"));
}

TEST_CASE("PromptEscape: an escaped character is a quoted part with its place", "[frontend][prompt][escape]")
{
    auto const read = readText(R"(rm ab\ c*)");
    REQUIRE(read.line.parts.size() == 1);
    auto const& command =
        std::get<CommandExpr>(std::get<ExprStmt>(read.line.parts[0].file.statements.at(0)->node).expr->node);
    auto const& parts = std::get<ProgramStage>(command.stages.at(0)).arguments.at(0).parts;
    REQUIRE(parts.size() == 4);
    CHECK(parts[1].kind == WordPartKind::Quoted);
    CHECK(parts[1].range == SourceRange { .line = 1, .column = 6, .endLine = 1, .endColumn = 8 });
    CHECK(parts[3].kind == WordPartKind::Glob);
    CHECK(parts[3].range == SourceRange { .line = 1, .column = 9, .endLine = 1, .endColumn = 10 });
}

TEST_CASE("PromptEscape: a backslash in front of a letter or digit", "[frontend][prompt][escape]")
{
    CHECK_THAT(typed(R"(echo \d)"), ContainsSubstring(R"(write '\d')"));
    CHECK_THAT(typed(R"(echo a\1)"), ContainsSubstring("in front of a letter or digit"));
    CHECK_THAT(typed(R"(rm a\n*)"), ContainsSubstring("together with the letter"));
    CHECK_THAT(typed(R"(dir \\server\share)"), ContainsSubstring("in front of a letter or digit"));
    CHECK_THAT(typed(R"(\ls -l)"), ContainsSubstring("write & ls for the program"));
    CHECK_THAT(typed("echo a\\\xc3\xa4"), ContainsSubstring("has no meaning"));
    CHECK_THAT(typed("cat My\\\xc2\xa0"
                     "Files"),
               ContainsSubstring("error"));
    CHECK_THAT(typed(R"(rm {a\ b,c})"), ContainsSubstring("cannot stand in '[…]' or '{…}'"));
    CHECK_THAT(typed(R"(rm [a\]b])"), ContainsSubstring("cannot stand in '[…]' or '{…}'"));
}

TEST_CASE("PromptEscape: a path from a drive keeps its backslashes", "[frontend][prompt][escape]")
{
    CHECK(wordsOf(R"(cd C:\Users)") == Words { "cd", R"(C:\Users)" });
    CHECK(wordsOf(R"(dir C:\ a)") == Words { "dir", R"(C:\)", "a" });
    CHECK(wordsOf(R"(C:\Tools\x.exe C:\a\*.txt)") == Words { R"(C:\Tools\x.exe)", R"(C:\a\<*>.txt)" });
    CHECK(readText("cd C:\\Users\\\necho a").line.parts.size() == 2);
    CHECK(readText("ls C:\\Users\\\nrm a").line.parts.size() == 2);
    CHECK_FALSE(readText("cd C:\\Users\\").line.isIncomplete);
}

TEST_CASE("PromptEscape: backslashes in strings", "[frontend][prompt][escape]")
{
    CHECK(wordsOf(R"(grep "\.cpp$" f)") == Words { "grep", R"(\.cpp$)", "f" });
    CHECK(wordsOf(R"(grep "a\|b" f)") == Words { "grep", R"(a\|b)", "f" });
    CHECK(wordsOf(R"(echo "a\nb")") == Words { "echo", R"(a\nb)" });
    CHECK(wordsOf(R"(echo "\$5 \"a\" \\")") == Words { "echo", R"($5 "a" \)" });
    CHECK(wordsOf(R"(echo 'a\ b\')") == Words { "echo", R"(a\ b\)" });
    CHECK(typed(R"(println "a\n")") == outcome(R"(println "a\n")"));
    CHECK_THAT(typed(R"(println "\d")"), ContainsSubstring(R"('\d' is no escape)"));
}

TEST_CASE("PromptEscape: a backslash at the end of a line continues the command",
          "[frontend][prompt][escape]")
{
    CHECK(wordsOf("docker run \\\n  --name a \\\n  b") == Words { "docker", "run", "--name", "a", "b" });
    CHECK(wordsOf("echo a \\\nb") == Words { "echo", "a", "b" });
    CHECK(wordsOf("echo a\\\n  b") == Words { "echo", "a", "b" });
    CHECK(wordsOf("echo a\\\nb\\\nc") == Words { "echo", "abc" });
    CHECK(wordsOf("echo \"a\"\\\n'b'") == Words { "echo", "ab" });
    CHECK(wordsOf("echo a \\\r\n  b") == Words { "echo", "a", "b" });
    CHECK(wordsOf("echo a \\\n// b") == Words { "echo", "a", "//", "b" });
    CHECK(wordsOf("echo a \\\n# b") == Words { "echo", "a" });
    CHECK(wordsOf("echo a \\\n") == Words { "echo", "a" });
    CHECK(wordsOf("cat a \\\n| wc \\\n> f") == Words { "cat", "a", "wc", "f" });
    CHECK(wordsOf("ls \\\n -l") == Words { "ls", "-l" });
    CHECK(typed("ls \\\n src") == typed("ls src"));
    CHECK(typed("echo a # b \\\necho c") == typed("echo a; echo c"));
    CHECK(typed("make \\\n && make a") == typed("make && make a"));
    CHECK(typed("make && \\\n make a") == typed("make && make a"));
    CHECK(typed("make; \\\n x + 1") == typed("make; x + 1"));
    CHECK(typed("echo a \\\n\n//bin/ls b") == typed("echo a; //bin/ls b"));
    CHECK(typed("echo a \\\n\necho b") == typed("echo a; echo b"));
    CHECK(typed("let g () =\n    & echo a \\\nb\necho c") == typed("let g () =\n    & echo a b\necho c"));
}

TEST_CASE("PromptEscape: a backslash at the end of the text", "[frontend][prompt][escape]")
{
    for (auto const* const text: { "docker run \\",
                                   "echo a\\",
                                   R"(echo "a"\)",
                                   "echo a\\ \\",
                                   "echo a | \\",
                                   "echo a > \\",
                                   "make && \\",
                                   "echo a \\\n b \\",
                                   "let g () = & echo a \\" })
    {
        CAPTURE(text);
        auto const read = readText(text);
        CHECK(read.line.isIncomplete);
        CHECK_FALSE(read.messages.empty());
    }
    for (auto const* const text: { "echo a\\\\", "echo a\\ ", "echo a\\b\\", "echo \\d" })
    {
        CAPTURE(text);
        CHECK_FALSE(readText(text).line.isIncomplete);
    }
}

TEST_CASE("PromptEscape: the output goes to where the errors go", "[frontend][prompt][escape]")
{
    CHECK_THAT(typed("echo a >&2"), ContainsSubstring("(>&2)"));
    CHECK(typed("echo a 1>&2") == typed("echo a >&2"));
    CHECK(typed("& echo a >&2") == typed("echo a >&2"));
    CHECK_THAT(typed("echo a > f >&2 b 2>&1"), ContainsSubstring("(2>&1)"));
    CHECK_THAT(typed("echo a >&3"), ContainsSubstring("without a '2'"));
    CHECK_THAT(typed("echo a >& 2"), ContainsSubstring("without a '2'"));
    CHECK_THAT(typed("echo a 2>&3"), ContainsSubstring("without a '1'"));
    CHECK_THAT(outcome("& echo a >&2"), ContainsSubstring("'>&' is only available at the prompt"));
    CHECK_THAT(outcome("& echo a 1>&2"), ContainsSubstring("'1>&' is only available at the prompt"));
}
