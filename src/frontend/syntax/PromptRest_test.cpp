// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>
#include <vector>

#include <frontend/prompt/TestPromptLines.hpp>
#include <frontend/syntax/PromptRest.hpp>

using namespace endo::frontend::syntax;

TEST_CASE("PromptRest: what is open at the end", "[frontend][prompt][rest]")
{
    for (std::string_view const text: {
             // `\` at the end
             "touch a \\",
             "touch a \\\r",
             "touch a \\  ",
             "touch a \\\nb \\",
             R"(touch a \\\)",
             // Here-documents
             "sort <<X",
             "sort <<X\r\na\r",
             "sort <<X\n X",
             "sort <<'X Y'\nX",
             "sort <<\"X\"\na\\",
             "sort << X",
             "sort <<\\X\na",
             "sort <<-X\n\tb",
             "sort <<A <<B\na\nA\nb",
             "sort <<X | ! wc\na",
             "sort <<X \\\n  -r\na",
             "sort <<X\na\\\nX",
             "! sort <<X (\n\na",
             "! echo \"a (\n\n",
             "! a &&\n\n",
             "let x = echo it's",
             "echo $(cat <<X\na\nX",
             "let x = cat <<X",
             // Strings
             "! echo \"a",
             "! echo \"a\nb \\\" c",
             "! echo 'a",
             "! echo don't",
             "let f () = & echo 'a",
             "! echo $'a\\'",
             "let s = $\"{a\"",
             R"(let s = $"{{{a "}" )",
             "echo # \" \n! echo \"",
             // Brackets
             "println (1 + ; echo b",
             "let xs = [ ! a\n  2;",
             "f() {\n  echo a",
             "f (a ]",
             // Comments
             "! a (* b",
             "let x = ) (* a (* b *)",
             // Operators
             "! a &&",
             "! a || # b",
             "! a |\n\n",
             "! a |>",
             "let x = ) =",
             "if ) then",
             "xs |> map (fun x ->",
             "match ) with",
             // Constructs of other shells
             "for x in a b; do",
             "for x in a b; do echo $x",
             "for x in a b; do\n\necho a\n\n",
             "f() {\n\n",
             "for x in a b\ndo\necho a",
             "if [ -f a ]; then",
             "if [ -f a ]; then\necho a\nelse\necho b",
             "if [ -f a ]; then\necho a\nelif [ -f b ]; then\necho b",
             "while true; do\nif a; then\necho b\nfi",
             "case $x in\na) echo a ;;",
         })
    {
        CAPTURE(text);
        CHECK(isOpenAtEnd(text));
    }
}

TEST_CASE("PromptRest: what a text ends in", "[frontend][prompt][rest]")
{
    CHECK(endOfRest("let a = [\n& b\n& c") == RestEnd::InBracket);
    CHECK(endOfRest("let a = [\n& b\n") == RestEnd::Closed); // an empty line
    CHECK(endOfRest("f (a {\n\nb") == RestEnd::InBody);
    CHECK(endOfRest("f (a) {\n\nb") == RestEnd::InBody);
    CHECK(endOfRest("let f () = {\n\nb") == RestEnd::InBody);
    CHECK(endOfRest("f () {\n\nb") == RestEnd::InText);
    CHECK(endOfRest("f ()\n{\n\nb") == RestEnd::InText);
    CHECK(endOfRest("function f {\n\nb") == RestEnd::InText);
    CHECK(endOfRest("f () {\nb (c\n}") == RestEnd::Closed); // what is inside ends, too
    CHECK(endOfRest("& a &&") == RestEnd::BehindOperator);
    CHECK(endOfRest("try\n& a\nfinally") == RestEnd::BehindOperator);
    CHECK(endOfRest("& cat <<X") == RestEnd::InText);
    CHECK(endOfRest("f (a \"b") == RestEnd::InText);
    CHECK(endOfRest("for x in a; do & b (c") == RestEnd::InText);
    CHECK(endOfRest("function f\n{\n& a (b)\n}\n\n& c") == RestEnd::Closed);
    CHECK(endOfRest("function f\n& a {b}\n& c") == RestEnd::InText);
    CHECK(endOfRest("function f\nif a\n& b\nend\n& c") == RestEnd::InText);
    CHECK(endOfRest("function f\nif a\n& b\nend\nend\n& c") == RestEnd::Closed);
    CHECK(endOfRest("function f\n& a (b)\n\n& c") == RestEnd::InText);
}

TEST_CASE("PromptRest: what is complete", "[frontend][prompt][rest]")
{
    for (std::string_view const text: {
             "",
             "! a",
             "touch a \\\\",
             "touch a \\b",
             "touch a \\\nb",
             "echo a # b \\",
             "echo a # don't",
             "// don't",
             "let x = ) // don't",
             "sort <<X\na\nX",
             "sort <<X\r\na\r\nX\r",
             "sort <<'X Y'\na\\\nX Y",
             "sort <<-X\na\n\t\tX",
             "sort <<A <<B\na\nA\n\"b\nB",
             "sort <<X \\\n  -r\na\nX",
             "sort <<< X",
             "echo $((1 << 2))",
             "let x = ) 1 << 2",
             R"(! echo "a ' (" 'b " (')",
             "! echo \"$(echo \")\")\"",
             "! echo $'it\\'s'",
             "let s = ) $\"{{\"",
             R"(let s = ) $"{a "}"} \" ")",
             // An empty line ends what only lacks its end.
             "! rm (*.txt\n",
             "! rm (*.txt\n  \nb",
             "for x in a; do echo a\n\n",
             "for x in a; do\n\necho a\ndone",
             "(* a\nb\n\nc",
             "! ls (* a *) b",
             "let x = ) (* don't *)",
             "let f x' = ) x' + 1",
             "let f (x: 'a) = )",
             "let f (x: list<'a>, y: 'b) = )",
             "type T 'a = )",
             "let x' = )",
             "println (1 + ]) )",
             "! a (* b *)",
             "let x = ) (* a (* b *) *)",
             "! echo do",
             "! echo else",
             "for x in a b; do echo $x; done",
             "while read x; do echo $x; done < a.txt",
             "if [ -f a ]; then cat a; elif b; then c; fi",
             "if [ -f a ]; then\necho a\nelif b; then\necho b\nfi",
             "case $x in a) echo a;; esac",
             "if ) then & echo a",
             "f() { echo a; }",
         })
    {
        CAPTURE(text);
        CHECK_FALSE(isOpenAtEnd(text));
    }
}

TEST_CASE("PromptRest: what a faulty text would define", "[frontend][prompt][rest]")
{
    using Names = std::vector<std::vector<std::string>>;
    CHECK(definitionsIn("let ok = )") == Names { { "ok" } });
    CHECK(definitionsIn("let clean dir other = )") == Names { { "clean" } });
    CHECK(definitionsIn("let clean") == Names { { "clean" } });
    CHECK(definitionsIn("private let mut a: i64 = )") == Names { { "a" } });
    CHECK(definitionsIn("let export A = )") == Names { { "A" } });
    CHECK(definitionsIn("let (a, { x = b }) = )").front().front() == "a");
    CHECK(definitionsIn("let a, _, b = )") == Names { { "a", "b" } });
    CHECK(definitionsIn("let f (a, b) = )") == Names { { "f" } });
    CHECK(definitionsIn("let rec f x = )\nand g x = 1") == Names { { "f" }, { "g" } });
    CHECK(definitionsIn("let rec f x = ) and g x = 1") == Names { { "f", "g" } });
    CHECK(definitionsIn("let f = \"a and b\"") == Names { { "f" } });
    CHECK(definitionsIn("type T = )") == Names { { "T" } });
    CHECK(definitionsIn("gc type T = )") == Names { { "T" } });
    CHECK(definitionsIn("own type T = )") == Names { { "T" } });
    CHECK(definitionsIn("type git") == Names { {} });
    CHECK(definitionsIn("module load gcc") == Names { {} });
    CHECK(definitionsIn("echo a ); let b = 1 && let c = 2") == Names { {}, { "b" }, { "c" } });
    CHECK(definitionsIn("let a = (\n  let b = 1\nlet c = 2") == Names { { "a" }, { "c" } });
    CHECK(definitionsIn("echo \"; let b = 1\"") == Names { {} });
}

TEST_CASE("PromptRest: a line that people type is open only if it is incomplete", "[frontend][prompt][rest]")
{
    for (auto const& line: endo::frontend::testing::readPromptLines(ENDO_PROMPT_LINES))
    {
        CAPTURE(line.text, line.expected);
        if (line.expected != "incomplete")
            CHECK_FALSE(isOpenAtEnd(line.text));
    }
}

TEST_CASE("PromptRest: what is not closed", "[frontend][prompt][rest]")
{
    auto const unclosed = [](std::string_view source) {
        auto const found = unclosedIn(source);
        return found ? found->what + " " + std::to_string(found->line) + " " + found->problem
                     : std::string {};
    };
    CHECK(unclosed("a\nb ( [") == "'(' 2 has no ')'");
    CHECK(unclosed("a ( [ )") == "'[' 1 has no ']'");
    CHECK(unclosed("a (\n\nb") == "'(' 1 has no ')'");
    CHECK(unclosed("a (\n\nb {") == "'{' 3 has no '}'");
    CHECK(unclosed("a\n(* b") == "'(*' 2 has no '*)'");
    CHECK(unclosed("if a; then if b; then c; fi") == "'then' 1 has no 'fi'");
    CHECK(unclosed("a <<X <<'Y Z'\nX") == "here-document 1 has no line 'Y Z' at its end");
    CHECK(unclosed("a <<X") == "here-document 1 has no line 'X' at its end");
    CHECK(unclosed("a 'b").starts_with("quote ' 1"));
    CHECK(unclosed("for x in a; do\nb (\n\n") == "'do' 1 has no 'done'");
    CHECK(unclosed("a &&").empty());
    CHECK(unclosed("a (b) 'c' {}\n").empty());
}
