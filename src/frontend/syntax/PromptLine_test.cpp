// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <iterator>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/SourcePosition.hpp>
#include <frontend/prompt/TestPromptLines.hpp>
#include <frontend/syntax/HereDocument.hpp>
#include <frontend/syntax/PromptLine.hpp>
#include <frontend/syntax/TestParser.hpp>
#include <frontend/syntax/TestWordScope.hpp>
#include <frontend/syntax/TokenCursor.hpp>

using Catch::Matchers::ContainsSubstring;
using namespace endo::frontend;
using namespace endo::frontend::syntax;
using endo::frontend::syntax::testing::outcome;
using endo::frontend::syntax::testing::TestWordScope;

namespace
{

constexpr auto Definitions =
    std::string_view { "let x = 6 ; let y = 2 ; let test = 5 ; let xs = [3; 1] ; let greet name = name ; "
                       "let now2 () = 1 ; let ll ...args = 1" };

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

/// @return One line for each part: its joiner, role and tree; behind that the messages.
[[nodiscard]] std::string shape(std::string_view text)
{
    auto const [line, messages] = readText(text);
    auto result = std::string {};
    for (auto const& part: line.parts)
    {
        constexpr auto Joiners = std::to_array<std::string_view>({ "; ", "&& ", "|| " });
        constexpr auto Roles = std::to_array<std::string_view>({ "statement ", "value ", "truth " });
        CHECK((!messages.empty() || syntax::testing::isSound(part.file)));
        CHECK((!messages.empty() || part.file.statements.size() == 1));
        result += Joiners.at(static_cast<std::size_t>(part.joiner));
        result += Roles.at(static_cast<std::size_t>(part.role));
        result += print(part.file) + "\n";
    }
    return result + messages;
}

/// A line and its parts, as shape() shows them.
struct LineCase
{
    std::string_view text;
    std::string_view shape;
};

} // namespace

TEST_CASE("PromptLine: a command prints as it does in a file", "[frontend][prompt][line]")
{
    for (auto const* const text:
         { "ls | head -n 3", "git show HEAD~1:a.cpp", "./a.sh 'b c' > out.txt", "echo a | (length) | cat" })
    {
        CAPTURE(text);
        CHECK(shape(text) == "; value " + outcome(std::string { "& " } + text) + "\n");
        CHECK(shape(std::string { "& " } + text) == shape(text));
    }
}

TEST_CASE("PromptLine: what divides a line", "[frontend][prompt][line]")
{
    auto const echo = [](std::string_view word) {
        return outcome(std::string { "& echo " } + std::string { word });
    };
    auto const one = echo("one");
    auto const two = echo("two");
    CHECK(shape("echo one; echo two") == "; value " + one + "\n; value " + two + "\n");
    CHECK(shape("echo one;") == "; value " + one + "\n");
    CHECK(shape("echo one\necho two") == "; value " + one + "\n; value " + two + "\n");
    CHECK(shape("echo one\n    echo two") == "; value " + one + "\n; value " + two + "\n");
    CHECK(shape("    echo one\n  echo two # b\n") == "; value " + one + "\n; value " + two + "\n");
    CHECK(shape("echo one && echo two || echo one")
          == "; value " + one + "\n&& value " + two + "\n|| value " + one + "\n");
    CHECK(shape("echo one; echo two || echo one")
          == "; value " + one + "\n; value " + two + "\n|| value " + one + "\n");
    CHECK(shape("echo one &&\n\n  echo two") == "; value " + one + "\n&& value " + two + "\n");
    CHECK(shape("  echo one\n&& echo two") == "; value " + one + "\n&& value " + two + "\n");
    CHECK(shape("echo one && x") == "; value " + one + "\n&& value x\n");
    CHECK(shape("echo one && let a = 1")
          == "; value " + one + "\n&& statement " + outcome("let a = 1") + "\n");
    CHECK(shape("true && echo two || false")
          == "; truth " + outcome("true") + "\n&& value " + two + "\n|| truth " + outcome("false") + "\n");
    CHECK(shape("echo one\n  | cat\n| wc") == "; value " + outcome("& echo one | cat | wc") + "\n");
    CHECK(shape("echo one |\ncat") == "; value " + outcome("& echo one | cat") + "\n");
}

TEST_CASE("PromptLine: values and statements", "[frontend][prompt][line]")
{
    auto const same = [](std::string_view role, std::string_view text) {
        CAPTURE(text);
        CHECK(shape(text) == "; " + std::string { role } + " " + outcome(text) + "\n");
    };
    for (auto const* const text: { "1+2",
                                   "x > 3 && y > 4",
                                   "x > 3 &&\n  y > 4",
                                   "xs |> length",
                                   "xs\n  |> length",
                                   "greet x",
                                   "if x > 1 then 2 else 3",
                                   "if x > 1 then\n  2\nelse\n  3",
                                   "match x with\n| 1 -> 2\n| _ -> 3",
                                   "(x\n  + 1)" })
        same("value", text);
    for (auto const* const text: { "let a = 1",
                                   "let f x =\n  x + 1",
                                   "let f a b = a && b",
                                   "let f a =\n  let c = a\n  c && a",
                                   "let a = x > 3 && y > 2",

                                   "type P = i64 where self > 0 && self < 9",
                                   "for i in xs do\n  println i",
                                   "x <- 3" })
        same("statement", text);
    auto const one = outcome("& echo one");
    CHECK(shape("x + 1\n  echo one") == "; value " + outcome("x + 1") + "\n; value " + one + "\n");
    CHECK(shape("1 +\n2") == "; value " + outcome("1 + 2") + "\n");
    CHECK(shape("xs |>\nlength") == "; value " + outcome("xs |> length") + "\n");
    CHECK(shape("  xs\n|> length") == "; value " + outcome("xs |> length") + "\n");
    CHECK(shape("let a = 1\n|| echo one")
          == "; statement " + outcome("let a = 1") + "\n|| value " + one + "\n");
    CHECK(shape("for i in xs do\n  println i\n&& echo one")
          == "; statement " + outcome("for i in xs do\n  println i") + "\n&& value " + one + "\n");
    CHECK(shape("let a=1; let mut b=\"c d\"")
          == "; statement " + outcome("let a = 1") + "\n; statement " + outcome("let mut b = \"c d\"")
                 + "\n");
    CHECK(shape("let a = 1; echo one") == "; statement " + outcome("let a = 1") + "\n; value " + one + "\n");
    CHECK(shape("let a = 1 && echo one")
          == "; statement " + outcome("let a = 1") + "\n&& value " + one + "\n");
    CHECK(shape("let f ...a = & ls -l ...a; echo one")
          == "; statement " + outcome("let f ...a = & ls -l ...a") + "\n; value " + one + "\n");
}

TEST_CASE("PromptLine: a construct in the middle of a line", "[frontend][prompt][line]")
{
    for (auto const* const construct: { "let f x =\n  x + 1",
                                        "if x > 1 then\n  2\nelse\n  3",
                                        "match x with\n| 1 -> 2\n| _ -> 3",
                                        "for i in xs do\n  println i\n  println i",
                                        "xs |> List.map (fun i ->\n  i + 1)" })
    {
        auto const text = std::string { "echo ä\tb; " } + construct + "\necho one";
        CAPTURE(text);
        auto const whole = readText(text);
        CHECK(whole.messages.empty());
        REQUIRE(whole.line.parts.size() == 3);
        CHECK(print(whole.line.parts[1].file) == outcome(construct));

        auto const again = readText(sourceFrom(text, whole.line.parts[1].range));
        CHECK(again.messages.empty());
        REQUIRE(again.line.parts.size() == 2);
        CHECK(again.line.parts[0].range == whole.line.parts[1].range);
        CHECK(again.line.parts[1].range == whole.line.parts[2].range);
        CHECK(print(again.line.parts[0].file) == outcome(construct));
    }
}

TEST_CASE("PromptLine: whether '&&' divides", "[frontend][prompt][line]")
{
    auto const divided = readText("x > 3 && echo big");
    REQUIRE(divided.line.parts.size() == 2);
    CHECK(divided.line.parts[0].deciding == Deciding::Yes);
    CHECK(divided.line.parts[1].deciding == Deciding::No);
    CHECK(readText("x > 3 && y > 4").line.parts.size() == 1);
    CHECK(readText("(x > 3 && y > 4) || false").line.parts.size() == 2);
    CHECK(readText("ls && x").line.parts.size() == 2);
    CHECK_THAT(readText("x > 3 && test -f a").messages, ContainsSubstring("& test -f a"));
}

TEST_CASE("PromptLine: a function does not divide the value of a name", "[frontend][prompt][line]")
{
    // Otherwise 'ok' would be 'x > 3', and nobody would see that 'now2' does not belong to it.
    for (auto const* const text: { "let ok = x > 3 && now2",
                                   "let ok = b || now2",
                                   "let ok = make && now2",
                                   "let ok = b && ll",
                                   "let ok = b && ll 1 2",
                                   "let ok =\n    b && now2",
                                   "ok <- x > 3 && now2" })
    {
        CAPTURE(text);
        CHECK(shape(text) == "; statement " + outcome(text) + "\n");
    }
    CHECK(readText("make && let ok = b && now2").line.parts.size() == 2);
    CHECK(readText("make && ok <- b && now2").line.parts.size() == 2);
    CHECK(readText("x > 3 && now2").line.parts.size() == 2);
    CHECK(readText("let ok = b && echo a").line.parts.size() == 2);
}

TEST_CASE("PromptLine: truth words and fallbacks in front of '&&'", "[frontend][prompt][line]")
{
    auto const hi = outcome("& echo hi");
    CHECK(shape("true && y > 3") == "; truth " + outcome("true") + "\n&& value " + outcome("y > 3") + "\n");
    CHECK(shape("x ?| 3 && echo hi") == "; value " + outcome("x ?| 3") + "\n&& value " + hi + "\n");
    CHECK(shape("let a = x ?| 3 && echo hi")
          == "; statement " + outcome("let a = x ?| 3") + "\n&& value " + hi + "\n");
    CHECK(shape("x ?| y > 3 && y > 4") == "; value " + outcome("x ?| y > 3 && y > 4") + "\n");
}

TEST_CASE("PromptLine: the next line can tell what a part is", "[frontend][prompt][line]")
{
    CHECK(shape("ls src\n| cat") == "; value " + outcome("& ls src | cat") + "\n");
    CHECK(shape("ls src # all\n\n  # more\n  | cat") == "; value " + outcome("& ls src | cat") + "\n");
    CHECK_THAT(readText("x\n| cat").messages, ContainsSubstring("cat <<< (x)"));
    CHECK_THAT(readText("greet\n  | cat").messages, ContainsSubstring("& greet | cat"));
    CHECK_THAT(readText("ls -a\n|> length").messages, ContainsSubstring("takes no options"));
    CHECK(readText("x; echo a\n| cat").messages.empty());
    CHECK(readText("x\n|| echo a").line.parts.size() == 2);
}

TEST_CASE("PromptLine: a line that begins with '&'", "[frontend][prompt][line]")
{
    auto const one = outcome("& echo one");
    CHECK(shape("echo one\n& echo one") == "; value " + one + "\n; value " + one + "\n");
    for (auto const* const text: { "let f () =\n  & cd a\n  & make",
                                   "for i in xs do\n  & cd a\n  & make",
                                   "if x > 1 then\n  & cd a\n  & make\nelse\n  & make" })
    {
        CAPTURE(text);
        auto const read = readText(text);
        CHECK(read.messages.empty());
        REQUIRE(read.line.parts.size() == 1);
        CHECK(print(read.line.parts[0].file) == outcome(text));
    }
    CHECK_THAT(readText("let f () =\n  & make &\n  & make").messages, ContainsSubstring("in the background"));
    // First on its line, a `&` starts a command, whatever is open.
    for (auto const* const text: { "let a = [\n& make\n& make\n]", "let a = (\n  & make\n  & make\n)" })
    {
        CAPTURE(text);
        auto const messages = readText(text).messages;
        CHECK_THAT(messages, ContainsSubstring("starts another command"));
        CHECK_THAT(messages, !ContainsSubstring("in the background"));
    }
}

TEST_CASE("PromptLine: values behind '&&' and '||' from left to right", "[frontend][prompt][line]")
{
    auto const make = outcome("& make");
    auto const test = outcome("x > 3");
    CHECK(shape("make && x > 3 || greet x")
          == "; value " + make + "\n&& value " + test + "\n|| value " + outcome("greet x") + "\n");
    CHECK(shape("make || x > 3 && greet x")
          == "; value " + make + "\n|| value " + test + "\n&& value " + outcome("greet x") + "\n");
    CHECK(shape("make && (x > 3 && y > 4)")
          == "; value " + make + "\n&& value " + outcome("(x > 3 && y > 4)") + "\n");
    CHECK(shape("make; x > 3 && y > 4")
          == "; value " + make + "\n; value " + outcome("x > 3 && y > 4") + "\n");
}

/// Reads each part of a line on its own, as sourceFrom() tells, and compares it with the part of the whole
/// line.
/// @param text A line; its last part can have an error.
void checkPartsAgain(std::string_view text, WordScope const& scope)
{
    auto diagnostics = Diagnostics { "" };
    auto const line = parseLine(std::string { text }, scope, diagnostics);
    for (auto const index: std::views::iota(std::size_t { 0 }, line.parts.size()))
    {
        auto const isWrong = diagnostics.hasErrors() && index + 1 == line.parts.size();
        auto const& part = line.parts[index];
        auto others = Diagnostics { "" };
        auto const again = parseLine(sourceFrom(text, part.range), scope, others, part.joiner);
        CAPTURE(text, index);
        REQUIRE((isWrong || !again.parts.empty()));
        if (isWrong)
            continue;
        auto const& first = again.parts.front();
        CHECK(print(first.file) == print(part.file));
        CHECK(first.range == part.range);
        CHECK(first.joiner == part.joiner);
        CHECK(first.role == part.role);
        CHECK(first.deciding == part.deciding);
        CHECK(first.nameChange == part.nameChange);
    }
}

TEST_CASE("PromptLine: a part that is read again is the same", "[frontend][prompt][line][corpus]")
{
    for (auto const& line: endo::frontend::testing::readPromptLines(ENDO_PROMPT_LINES))
        checkPartsAgain(line.text, TestWordScope { line.scope });
    for (auto const* const text: { "make && x > 3 || greet x",
                                   "make || x > 3 && y > 1 || y > 2",
                                   "true && x > 3 || y > 1",
                                   "x > 3 && y > 1 && make && x > 3 && y > 1",
                                   "make && let a = x > 3 && y > 1",
                                   "make; x > 3 && y > 1",
                                   "x > 3 // a\n//bin/ls a; // b && x > 3 && y > 1" })
        checkPartsAgain(text, TestWordScope { Definitions });
}

namespace
{

/// The names of a scope, and how often it was asked for one.
class CountingScope final: public WordScope
{
  public:
    [[nodiscard]] WordMeaning meaningOf(std::string_view name) const override
    {
        ++asked;
        return _names.meaningOf(name);
    }

    mutable int asked = 0;

  private:
    TestWordScope _names { "" };
};

/// @return The source with blanks for each character in front of a place. The parser reads the result as that
/// of
///         sourceFrom(), which leaves the lines above empty.
std::string blankedSource(std::string_view source, SourceRange const& place)
{
    auto const text = textFrom(source, place);
    auto result = std::string { source.substr(0, source.size() - text.size()) };
    std::ranges::replace_if(result, [](char each) { return each != '\n' && each != '\r'; }, ' ');
    return result.append(text);
}

/// @return All that is known of a part and what was found in it.
std::string describe(LinePart const& part)
{
    auto const& range = part.range;
    return std::format("{} {}:{}-{}:{} joiner {} role {} deciding {} names {} block {}",
                       print(part.file),
                       range.line,
                       range.column,
                       range.endLine,
                       range.endColumn,
                       std::to_underlying(part.joiner),
                       std::to_underlying(part.role),
                       std::to_underlying(part.deciding),
                       std::to_underlying(part.nameChange),
                       part.blockColumn.value_or(0));
}

/// @param behind Where the next part starts; what is found there does not belong to the part.
std::string describe(Diagnostics const& diagnostics, std::optional<SourcePosition> behind)
{
    auto text = std::string {};
    for (auto const& each: diagnostics.all())
        if (!behind || (each.severity != Severity::Error && startOf(each.range) < *behind))
            text += std::format("{}:{} {}\n", each.range.line, each.range.column, each.message);
    return text;
}

std::string describe(std::vector<LineToken> const& tokens, std::optional<SourcePosition> behind)
{
    auto text = std::string {};
    for (auto const& each: tokens)
        if (!behind || startOf(each.range) < *behind)
            text += std::format("{}@{}:{}-{}:{} ",
                                std::to_underlying(each.kind),
                                each.range.line,
                                each.range.column,
                                each.range.endLine,
                                each.range.endColumn);
    return text;
}

/// Divides a text by reading it to its end for each part, and by stopping at the next one, and compares.
/// @return The number of parts.
int checkCuts(std::string const& text, WordScope const& scope)
{
    CAPTURE(text);
    auto whole = text;
    auto rest = text;
    auto joiner = Joiner::Always;
    auto count = 0;
    while (true)
    {
        auto wholeDiagnostics = Diagnostics { "" };
        auto const line = parseLine(whole, scope, wholeDiagnostics, joiner);
        auto firstDiagnostics = Diagnostics { "" };
        auto const [first, next] = parseFirstPart(rest, scope, firstDiagnostics, joiner);
        CHECK(next.has_value() == (line.parts.size() > 1));
        CHECK(first.parts.empty() == line.parts.empty());
        if (next.has_value() != (line.parts.size() > 1) || first.parts.empty() || line.parts.empty())
            return count;
        ++count;
        auto const behind = next ? std::optional { startOf(line.parts[1].range) } : std::nullopt;
        CHECK(describe(first.parts.front()) == describe(line.parts.front()));
        CHECK(describe(firstDiagnostics, behind) == describe(wholeDiagnostics, behind));
        CHECK(describe(first.tokens, behind) == describe(line.tokens, behind));
        if (!next)
        {
            CHECK(first.isIncomplete == line.isIncomplete);
            return count;
        }
        CHECK(startOf(next->place) == *behind);
        CHECK(next->joiner == line.parts[1].joiner);
        joiner = next->joiner;
        whole = blankedSource(text, line.parts[1].range);
        rest = sourceFrom(text, next->place);
    }
}

} // namespace

TEST_CASE("PromptLine: the first part ends where that of the whole line does",
          "[frontend][prompt][line][corpus]")
{
    auto const lines = endo::frontend::testing::readPromptLines(ENDO_PROMPT_LINES);
    auto count = 0;
    for (auto const& line: lines)
    {
        auto const scope = TestWordScope { line.scope };
        for (auto const length: std::views::iota(std::size_t { 0 }, line.text.size()))
            count += checkCuts(line.text.substr(0, length), scope);
        // What follows must not slip into the part.
        for (auto const* const behind:
             { "", "\necho b", "; echo \"b", " && x > 3 # c\n# d\n  e", "\r\n\tb (* c" })
            count += checkCuts(line.text + behind, scope);
    }
    // Neighbours, as in a pasted text.
    for (auto const& [line, behind]: lines | std::views::adjacent<2>)
        count += checkCuts(line.text + "\n" + behind.text + "\n" + line.text, TestWordScope { line.scope });
    CHECK(count > 10'000);
}

TEST_CASE("PromptLine: the first part does not cost more if more follows", "[frontend][prompt][line]")
{
    auto const askedFor = [](std::string text) {
        auto const scope = CountingScope {};
        auto diagnostics = Diagnostics { "" };
        auto const first = parseFirstPart(std::move(text), scope, diagnostics);
        CHECK(first.line.parts.size() == 1);
        return scope.asked;
    };
    auto many = std::string { "echo a" };
    for ([[maybe_unused]] auto const index: std::views::iota(0, 1000))
        many += "\necho a | wc";
    CHECK(askedFor(many) == askedFor("echo a\necho a"));
}

TEST_CASE("PromptLine: names that a definition brings", "[frontend][prompt][line]")
{
    for (auto const* const text:
         { "let rec f x = b and g = b && f 1", "let rec c = 1 and d = c > 0 && c < 2" })
    {
        CAPTURE(text);
        CHECK(shape(text) == "; statement " + outcome(text) + "\n");
    }
    CHECK(readText("let rec f = true && echo a").line.parts.size() == 1);
    CHECK(readText("let f = x && echo a").line.parts.size() == 2);
}

TEST_CASE("PromptLine: an assignment behind a condition", "[frontend][prompt][line]")
{
    CHECK_THAT(readText("x > 3 && x <- 3").messages, ContainsSubstring("write if … then x <- …"));
    CHECK_THAT(readText("x > 3 || x <- 3").messages, ContainsSubstring("write if not (…) then x <- …"));
    CHECK(readText("make && x <- 3").messages.empty());
}

TEST_CASE("PromptLine: a carriage return at the end", "[frontend][prompt][line]")
{
    CHECK(shape("echo one\r") == shape("echo one"));
    CHECK(shape("echo one\r\necho two\r") == shape("echo one\necho two"));
}

TEST_CASE("PromptLine: tabs in the indentation", "[frontend][prompt][line]")
{
    auto const one = outcome("& echo one");
    CHECK(shape("echo one\n\techo one") == "; value " + one + "\n; value " + one + "\n");
    CHECK(shape("\techo one |\n\t\tcat") == "; value " + outcome("& echo one | cat") + "\n");
    CHECK(shape("let f x =\n\tx + 1") == "; statement " + outcome("let f x =\n  x + 1") + "\n");
}

TEST_CASE("PromptLine: parts that can change the names", "[frontend][prompt][line]")
{
    for (auto const* const text: { "cd a",
                                   "source a.endo",
                                   ". a.endo",
                                   "dirconfig allow",
                                   "& cd a",
                                   "cd",
                                   "if x > 1 then & cd a",
                                   "& { A = \"1\" } cd a",
                                   "for i in xs do\n  & cd a" })
    {
        CAPTURE(text);
        auto const read = readText(text);
        REQUIRE(read.line.parts.size() == 1);
        CHECK(read.line.parts[0].nameChange == NameChange::Possible);
    }
    for (auto const* const text: { "cdrecord a", "echo cd", "x", "\"cd\" a" })
    {
        CAPTURE(text);
        CHECK(readText(text).line.parts.at(0).nameChange == NameChange::None);
    }
}

TEST_CASE("PromptLine: lines without a part", "[frontend][prompt][line]")
{
    for (auto const* const text: { "", "   ", "# a", "\n\n  # a\n" })
    {
        CAPTURE(text);
        auto const read = readText(text);
        CHECK(read.line.parts.empty());
        CHECK(read.messages.empty());
        CHECK_FALSE(read.line.isIncomplete);
    }
}

TEST_CASE("PromptLine: when more text is needed", "[frontend][prompt][line]")
{
    for (auto const* const text:
         { "ls |",    "echo a &&",      "echo a ||",  "let x =",      "(1 +",           "\"abc",
           "'abc",    "x + 1; \"abc",   "if x then",  "[1; 2",        "x > 3 &&",       "1 +",
           "xs |>",   "if x",           "let f a =",  "match x with", "echo \"a",       "(* a",
           "echo (x", "for i in xs do", "(let a = 1", "{ a = 1",      "greet (fun i ->" })
    {
        CAPTURE(text);
        auto const read = readText(text);
        CHECK(read.line.isIncomplete);
        CHECK_FALSE(read.messages.empty());
    }
    for (auto const* const text: { ")",
                                   "let = 3",
                                   "ls | | cat",
                                   "; ls",
                                   "echo a;; echo b",
                                   "&& ls",
                                   "| ls",
                                   "echo a; && ls",
                                   "x &&; ls",
                                   "test -f a",
                                   "(1 + )",
                                   "let a = ls -la",
                                   "echo a | )",
                                   "ls >",
                                   "ls 2>",
                                   "ls <",
                                   "&",
                                   "& { A = \"1\" }",
                                   "x > 3 && let a = 1" })
    {
        CAPTURE(text);
        auto const read = readText(text);
        CHECK_FALSE(read.line.isIncomplete);
        CHECK_FALSE(read.messages.empty());
    }
}

TEST_CASE("PromptLine: an error is in the last part", "[frontend][prompt][line]")
{
    auto const read = readText("echo a; let b = (1 +; echo c");
    REQUIRE(read.line.parts.size() == 2);
    CHECK(read.line.parts[1].range.column == 9);
}

TEST_CASE("PromptLine: a command as the value of a name", "[frontend][prompt][line]")
{
    CHECK_THAT(readText("let x = git status").messages, ContainsSubstring("let x = (& git status)?"));
    CHECK_THAT(readText("let d = date +%s; ls").messages, ContainsSubstring("let d = (& date +%s)?"));
    CHECK_THAT(readText("let l = ls -la").messages, ContainsSubstring("let l = (& ls -la)?"));
    for (auto const* const text: { "let a = sort (xs)", "let a = x - 1", "let a = greet x", "let a = z" })
    {
        CAPTURE(text);
        CHECK(readText(text).messages.empty());
    }
}

TEST_CASE("PromptLine: the source from a place on", "[frontend][prompt][line]")
{
    auto const read = readText("echo a; echo b");
    REQUIRE(read.line.parts.size() == 2);
    CHECK(sourceFrom("echo a; echo b", read.line.parts[1].range) == "        echo b");
    CHECK(sourceFrom("ä\tb\r\n\tc; d", { .line = 2, .column = 5, .endLine = 2, .endColumn = 6 })
          == "\n    d");
    CHECK(sourceFrom("a; b", { .line = 1, .column = 4, .endLine = 1, .endColumn = 5 }) == "   b");
}

TEST_CASE("PromptLine: a file still needs its '&'", "[frontend][prompt][line]")
{
    CHECK_THAT(outcome("ls -la /tmp"), ContainsSubstring("commands in files start with '&'"));
    CHECK_THAT(outcome("& ls; ls"), ContainsSubstring("';' does not separate commands in files"));
    CHECK_THAT(readText("let f () =\n  git --version").messages, ContainsSubstring("start with '&'"));
}

/// @return Whether an error is about something that a later task of the plan brings.
[[nodiscard]] bool isForLater(std::string_view message)
{
    constexpr auto Later = std::to_array<std::string_view>({
        "is not supported yet",
        "is only available at the prompt",
        "is not possible here",
        "is not available in files",
        "is not replaced in this string",
    });
    return std::ranges::any_of(Later, [&](auto const part) { return message.contains(part); });
}

TEST_CASE("PromptLine: the lines that people type", "[frontend][prompt][line][corpus]")
{
    auto count = std::size_t { 0 };
    for (auto const& line: endo::frontend::testing::readPromptLines(ENDO_PROMPT_LINES))
    {
        auto diagnostics = Diagnostics { "" };
        auto const read = parseLine(line.text, TestWordScope { line.scope }, diagnostics);
        CAPTURE(line.scope, line.text);
        if (diagnostics.hasErrors() && isForLater(diagnostics.all().front().message))
            continue;
        // Here-documents come with the next version.
        if (HereDocuments == HereDocumentSupport::Refused && diagnostics.hasErrors()
            && diagnostics.all().front().message.starts_with("here-documents come"))
            continue;
        if (line.expected == "incomplete")
        {
            CHECK(read.isIncomplete);
            continue;
        }
        if (line.expected.starts_with("error:"))
            continue;
        auto const text =
            diagnostics.hasErrors() ? formatDiagnostic(diagnostics.all().front(), line.text) : "";
        CAPTURE(line.expected, text);
        CHECK_FALSE(diagnostics.hasErrors());
        auto const parts = line.expected == "nothing"
                               ? 0
                               : std::ranges::distance(
                                     line.expected | std::views::split(endo::frontend::testing::PartDivider));
        CHECK(std::ssize(read.parts) == parts);
        ++count;
    }
    CHECK(count > 250);
}

TEST_CASE("PromptLine: a line that is not typed to its end", "[frontend][prompt][line][corpus]")
{
    for (auto const& line: endo::frontend::testing::readPromptLines(ENDO_PROMPT_LINES))
        for (auto const length: std::views::iota(std::size_t { 0 }, line.text.size()))
        {
            auto const text = line.text.substr(0, length);
            auto diagnostics = Diagnostics { "" };
            auto const read = parseLine(text, TestWordScope { line.scope }, diagnostics);
            CAPTURE(text);
            CHECK((!read.isIncomplete || diagnostics.hasErrors()));
            CHECK((!diagnostics.hasErrors() || !read.parts.empty() || read.isIncomplete));
        }
}

TEST_CASE("Prompt line: looking ahead keeps no comment", "[frontend][prompt][comments]")
{
    // As the parser does at the start of each part, and in front of `&&`.
    auto cursor = syntax::TokenCursor { "let a = 1 # one\n(* two *) let b = 2 (* three *)\nb // four\n",
                                        syntax::Dialect::Prompt };
    cursor.startPart();
    while (cursor.current().kind != endo::Token::EndOfInput)
    {
        std::ignore = cursor.hasPathBehind();
        cursor.advance();
        if (cursor.current().isFirstOnLine)
            cursor.startPart();
    }
    auto const texts = cursor.comments() | std::views::transform(&syntax::Comment::text);
    CHECK(std::vector<std::string> { std::from_range, texts }
          == std::vector<std::string> { "# one", "(* two *)", "(* three *)", "// four" });
}
