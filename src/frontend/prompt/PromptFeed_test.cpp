// SPDX-License-Identifier: Apache-2.0
#include <core/platform/testing/InMemoryFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <variant>
#include <vector>

#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/prompt/Prompt.hpp>
#include <frontend/prompt/PromptFeed.hpp>
#include <frontend/prompt/TestRefusedLines.hpp>
#include <frontend/syntax/TestHereDocuments.hpp>
#include <typedtree/Text.hpp>

using namespace endo::frontend;

namespace
{

using Texts = std::vector<std::string>;

/// @param input Lines that come one by one.
/// @return What stands in front of a text with this status in textsOf().
std::string_view markOf(InputStatus status)
{
    if (status == InputStatus::Faulty)
        return "faulty: ";
    return status == InputStatus::Incomplete ? "incomplete: " : "";
}

/// @return The texts that are given out, with `faulty: ` or `incomplete: ` in front of those that do not run.
Texts textsOf(std::string_view input)
{
    auto files = core::platform::testing::InMemoryFileSystem {};
    auto frontEnd = PromptFrontEnd { Catalogue::builtIn(), files, {} };
    auto feed = PromptFeed { frontEnd };
    auto texts = Texts {};
    auto const take = [&] {
        while (auto const item = feed.next())
        {
            auto const* const text = std::get_if<FeedText>(&*item);
            if (text == nullptr)
                continue;
            auto line = frontEnd.readLine(text->text, "/");
            auto const status = line.status();
            texts.push_back(std::string { markOf(status) } + text->text);
            // All of it runs and counts.
            while (auto const part = line.next(PartEnd::Succeeded, "/").value_or(std::nullopt))
            {
                auto counted = std::vector<endo::typedtree::BindingId> {};
                for (auto const index: std::views::iota(std::size_t { 0 }, part->tree.bindings().size()))
                    counted.push_back(static_cast<endo::typedtree::BindingId>(index));
                std::ignore = frontEnd.finished(part->session, counted, PartEnd::Succeeded);
            }
        }
    };
    for (auto const line: input | std::views::split('\n'))
    {
        feed.add(line | std::ranges::to<std::string>());
        take();
    }
    feed.end();
    take();
    return texts;
}

} // namespace

TEST_CASE("PromptFeed: a block is one text", "[frontend][prompt][feed]")
{
    auto const* const withElif =
        "if a > 5 then\n  println \"big\"\nelif a > 2 then\n  println \"middle\"\nelse\n  println "
        "\"small\"";
    auto const* const mutual =
        "let rec even (n: i64): bool =\n  n == 0 || odd (n - 1)\nand odd (n: i64): bool =\n  n != 0 && "
        "even (n - 1)";
    // Each block stands between two commands, and is given out as it is.
    for (std::string const block: {
             "if a > 5 then\n    println \"big\"\nelse\n    println \"small\"",
             withElif,
             "match a with\n| 1 -> println \"one\"\n| 2 -> println \"two\"\n| _ -> println \"more\"",
             "match a with\n| 1 ->\n  println \"one\"\n| _ ->\n  println \"more\"",
             "try\n  println ((File.readAll \"a\")?)\nwith\n| _ -> println \"b\"",
             "try\n  println \"a\"\nfinally\n  println \"b\"",
             mutual,
             "let f (x: i64) =\n  let y = x + 1\n  let z = y + 1\n  z",
             "let g (x: i64) =\n  let y = x + 1\n\n  y",
             "for x in [1; 2] do\n  println x",
             "type T =\n  | A\n  | B",
             "let xs = [\n  1;\n  2\n]",
         })
    {
        CAPTURE(block);
        CHECK(textsOf("let a = 7\n" + block + "\necho end") == Texts { "let a = 7", block, "echo end" });
        CHECK(textsOf("let a = 7\n" + block) == Texts { "let a = 7", block });
    }
}

TEST_CASE("PromptFeed: lines that stand alone", "[frontend][prompt][feed]")
{
    CHECK(textsOf("echo a\n\n# note\n  echo b") == Texts { "echo a", "  echo b" });
    // What the block defines is known when the next line is read.
    CHECK(textsOf("let f x =\n  x + 1\nf 3") == Texts { "let f x =\n  x + 1", "f 3" });
    CHECK(textsOf("echo a\nif true then") == Texts { "echo a", "incomplete: if true then" });
    CHECK(textsOf("").empty());
}

TEST_CASE("PromptFeed: nothing of a faulty block runs", "[frontend][prompt][feed]")
{
    CHECK(textsOf("if true then\n  let = 3\n  echo a\nelse\n  echo b\necho end")
          == Texts { "faulty: if true then\n  let = 3", "echo end" });
    // This mistake is found when the block is complete.
    CHECK(textsOf("if true then\n  println (1 + \"a\")\nelse\n  println \"b\"\necho end")
          == Texts { "faulty: if true then\n  println (1 + \"a\")\nelse\n  println \"b\"", "echo end" });
    CHECK(textsOf("if nosuch then println \"a\"\nelse\n  println \"b\"\necho end")
          == Texts { "faulty: if nosuch then println \"a\"", "echo end" });
    // The first line has run already, so what follows is an error and does not run either.
    CHECK(textsOf("if true then println \"a\"\nelse\n  println \"b\"\necho end")
          == Texts { "if true then println \"a\"", "faulty: else", "echo end" });
}

TEST_CASE("PromptFeed: what belongs to a refused line does not run", "[frontend][prompt][feed]")
{
    /// Lines that come one by one, and the last one that is given out with them.
    struct Refused
    {
        std::string text;     ///< The text. Each `TRACE` in it is a command that must not run.
        std::string givenOut; ///< Its first lines, which are given out for the message.
    };

    // Not here: `\` at the end and here-documents are right on lines without a mistake, once they are read.
    for (auto const& [text, givenOut]: {
             Refused { .text = "! touch a \\\nTRACE", .givenOut = "! touch a \\" },
             Refused { .text = "! touch a \\\nb \\\nTRACE", .givenOut = "! touch a \\" },
             Refused { .text = "! sort <<X\nTRACE\n\n  TRACE\nX", .givenOut = "! sort <<X" },
             Refused { .text = "! sort <<'X'\nTRACE\nX", .givenOut = "! sort <<'X'" },
             Refused { .text = "! sort <<-X\nTRACE\n\tX", .givenOut = "! sort <<-X" },
             Refused { .text = "! cat <<A <<B\nTRACE\nA\nTRACE\nB", .givenOut = "! cat <<A <<B" },
             Refused { .text = "echo a; ! cat <<A; echo b\nTRACE\nA",
                       .givenOut = "echo a; ! cat <<A; echo b" },
             Refused { .text = "! cat <<A \\\n  -n\nTRACE\nA", .givenOut = "! cat <<A \\" },
             Refused { .text = "! echo \"a\nTRACE\n\"", .givenOut = "! echo \"a" },
             Refused { .text = "! echo 'a\nTRACE\n'", .givenOut = "! echo 'a" },
             Refused { .text = "let x = ) + [\nTRACE\n]", .givenOut = "let x = ) + [" },
             Refused { .text = "! a (* b\nTRACE\n*)", .givenOut = "! a (* b" },
             Refused { .text = "! a\n|| TRACE\n&& TRACE", .givenOut = "! a" },
             Refused { .text = "for x in a b; do\nTRACE\ndone", .givenOut = "for x in a b; do" },
             Refused { .text = "if [ -f a ]; then\nTRACE\nelse\nTRACE\nfi", .givenOut = "if [ -f a ]; then" },
             // The mistake is found by the checks, and the end is still missing.
             Refused { .text = "println nosuch; echo \"a\nTRACE\n\"",
                       .givenOut = "println nosuch; echo \"a" },
         })
    {
        CAPTURE(text);
        CHECK(textsOf("echo start\n" + text + "\necho end")
              == Texts { "echo start", "faulty: " + givenOut, "echo end" });
        CHECK(textsOf(text) == Texts { "faulty: " + givenOut });
    }
    // Nobody knows how many commands belong to an operator at the end of a refused line.
    CHECK(textsOf("! a &&\nTRACE\nTRACE\n\necho end") == Texts { "faulty: ! a &&", "echo end" });
    // Here, the next line is needed before there is a message.
    CHECK(textsOf("println nosuch &&\nTRACE\necho end")
          == Texts { "faulty: println nosuch &&\nTRACE", "echo end" });
    CHECK(textsOf("if ! a then\n  TRACE\n\n  TRACE\necho end")
          == Texts { "faulty: if ! a then\n  TRACE\n\n  TRACE", "echo end" });
    // Whether the lines are right or not, none of them is a command.
    for (std::string const text: { "touch a.txt \\\nTRACE", "sort <<X\nTRACE\nX", "sort <<-'X'\nTRACE\n\tX" })
    {
        CAPTURE(text);
        auto const texts = textsOf(text + "\necho end");
        CHECK(texts.back() == "echo end");
        CHECK_FALSE(std::ranges::contains(texts, "TRACE"));
    }
    // These lines are done, so the next one is on its own.
    for (std::string const text: { "! a",
                                   "let f (x: 'a) = )",
                                   "println nosuch",
                                   "echo a # don't )",
                                   "for x in a b; do echo $x; done" })
    {
        CAPTURE(text);
        CHECK(textsOf(text + "\necho end").back() == "echo end");
    }
}

TEST_CASE("PromptFeed: '!' in front of a name", "[frontend][prompt][feed]")
{
    CHECK(textsOf("!ok || echo a\necho end") == Texts { "faulty: !ok || echo a", "echo end" });
}

TEST_CASE("PromptFeed: a name whose definition had a mistake", "[frontend][prompt][feed]")
{
    CHECK(textsOf("let clean dir = nosuch\nclean build || echo a\n& clean build\nlet clean = 1\nclean")
          == Texts { "faulty: let clean dir = nosuch",
                     "faulty: clean build || echo a",
                     "& clean build",
                     "let clean = 1",
                     "clean" });
    CHECK(textsOf("let clean dir =\n  let = 3\n  dir\nclean build")
          == Texts { "faulty: let clean dir =\n  let = 3", "faulty: clean build" });
}

TEST_CASE("PromptFeed: a 'let rec' whose partner is in the next line", "[frontend][prompt][feed]")
{
    std::string const even = "let rec even (n: i64): bool = if n == 0 then true else odd (n - 1)";
    std::string const odd = "and odd (n: i64): bool = if n == 0 then false else even (n - 1)";
    CHECK(textsOf(even + "\n" + odd + "\neven 4") == Texts { even + "\n" + odd, "even 4" });
    CHECK(textsOf(even + "\necho a") == Texts { "faulty: " + even, "echo a" });
    CHECK(textsOf(even) == Texts { "faulty: " + even });
}

namespace
{

/// @param input Lines that come one by one.
/// @return What is given out, and in between, in parentheses, what is said about dropped lines.
Texts textsAndNotices(std::string_view input)
{
    auto files = core::platform::testing::InMemoryFileSystem {};
    auto const frontEnd = PromptFrontEnd { Catalogue::builtIn(), files, {} };
    auto feed = PromptFeed { frontEnd };
    auto texts = Texts {};
    auto const take = [&] {
        while (auto const item = feed.next())
        {
            auto const* const notice = std::get_if<FeedNotice>(&*item);
            texts.push_back(notice != nullptr ? "(" + notice->message + ")" : std::get<FeedText>(*item).text);
        }
    };
    for (auto const line: input | std::views::split('\n'))
    {
        feed.add(line | std::ranges::to<std::string>());
        take();
    }
    feed.end();
    take();
    return texts;
}

} // namespace

TEST_CASE("PromptFeed: an empty line ends what is only not closed", "[frontend][prompt][feed]")
{
    /// A refused line, and what is said to be open in it.
    struct Case
    {
        std::string line;
        std::string open;
    };

    for (auto const& [line, open]: {
             Case { .line = "! rm (*.txt", .open = "'(' in line 1 has no ')'" },
             Case { .line = "! find . -name (*.c", .open = "'(' in line 1 has no ')'" },
             Case { .line = "println nosuch; echo (a", .open = "'(' in line 1 has no ')'" },
             Case { .line = "let x = ) + [", .open = "'[' in line 1 has no ']'" },
             Case { .line = "if 1 == 1; then println \"x\"", .open = "'then' in line 1 has no 'fi'" },
             Case { .line = "for x in [1; 2]; do println x", .open = "'do' in line 1 has no 'done'" },
         })
    {
        CAPTURE(line);
        CHECK(textsAndNotices(line + "\necho a\necho b\n\necho c\n\necho d")
              == Texts { line,
                         "(lines 2 to 3 belong to the refused line 1 and did not run: the " + open + ")",
                         "echo c",
                         "echo d" });
        CHECK(textsAndNotices(line + "\n\necho c") == Texts { line, "echo c" });
        CHECK(textsAndNotices(line) == Texts { line });
    }
}

TEST_CASE("PromptFeed: an empty line does not end the body of a loop of another shell",
          "[frontend][prompt][feed]")
{
    for (std::string const block: {
             "for x in a b; do\n\necho TRACE\n\n\necho TRACE\ndone",
             "for x in a b; do # note\n\necho TRACE\ndone",
             "for x in a b\ndo\n\necho TRACE\ndone",
             "while read x; do\nif [ -f a ]; then\n\necho TRACE\nfi\n\necho TRACE\ndone < a.txt",
             "if [ -f a ]; then\n\necho TRACE\nelse\n\necho TRACE\nfi",
             "if [ -f a ]; then\necho TRACE\nelif [ -f b ]; then\n\necho TRACE\nfi",
             "case $1 in\n\na)\n\necho TRACE;;\nesac",
             "f() {\n\necho TRACE\n\necho TRACE\n}",
             "for x in a b; do\nrm (*.txt\n\necho TRACE\ndone",
         })
    {
        CAPTURE(block);
        auto const isTrace = [](std::string const& text) {
            return text == "echo TRACE";
        };
        auto const texts = textsAndNotices(block + "\necho end");
        CHECK(texts.back() == "echo end");
        CHECK(std::ranges::none_of(texts, isTrace));
        CHECK(texts.size() == 3);
        CHECK(std::ranges::none_of(textsAndNotices(block), isTrace));
    }
    CHECK(textsAndNotices("for x in a b; do\n\necho TRACE\n\necho TRACE\n")
          == Texts { "for x in a b; do",
                     "(lines 2 to 5 belong to the refused line 1 and did not run: the 'do' in line 1 has no "
                     "'done')" });
}

TEST_CASE("PromptFeed: what a missing quote or end takes is said", "[frontend][prompt][feed]")
{
    /// A refused line, and what is said to be open in it.
    struct Case
    {
        std::string line;
        std::string open;
    };

    for (auto const& [line, open]: {
             Case { .line = "! git commit -m it's done (fix", .open = "quote ' in line 3 is not closed" },
             Case { .line = "git commit -m it's done (fix", .open = "quote ' in line 3 is not closed" },
             Case { .line = "let y: i64 = \"a\"; echo it's", .open = "quote ' in line 3 is not closed" },
             Case { .line = "alias ll='ls -l", .open = "quote ' in line 3 is not closed" },
             Case { .line = "let s = $\"{nosuch\"", .open = "quote \" in line 3 is not closed" },
             Case { .line = "! echo \"a", .open = "quote \" in line 3 is not closed" },
             Case { .line = "! sort <<X (", .open = "here-document in line 3 has no line 'X' at its end" },
         })
    {
        CAPTURE(line);
        CHECK(textsAndNotices("echo a\n\n" + line + "\necho TRACE\n\necho TRACE\n\n")
              == Texts { "echo a",
                         line
                             + ((line.starts_with("git") || line.starts_with("let s"))
                                    ? "\necho TRACE\n\necho TRACE\n\n"
                                    : ""),
                         "(lines 4 to 6 belong to the refused line 3 and did not run: the " + open + ")" });
    }
}

TEST_CASE("PromptFeed: what belongs to a refused line is said once", "[frontend][prompt][feed]")
{
    CHECK(
        textsAndNotices("! sort <<X\necho TRACE\nX\necho end")
        == Texts { "! sort <<X", "(lines 2 to 3 belong to the refused line 1 and did not run)", "echo end" });
    CHECK(textsAndNotices("! touch a \\\necho TRACE\necho end")
          == Texts { "! touch a \\", "(line 2 belongs to the refused line 1 and did not run)", "echo end" });
    CHECK(textsAndNotices("if ! a then b )\n  echo TRACE\nelse\n  echo TRACE\n! c\necho end")
          == Texts { "if ! a then b )",
                     "(lines 2 to 4 belong to the refused line 1 and did not run)",
                     "! c",
                     "echo end" });
    // The message about a block shows all of it.
    CHECK(textsAndNotices("if true then\n  println (1 + \"a\")\nelse\n  println \"b\"\necho end")
          == Texts { "if true then\n  println (1 + \"a\")\nelse\n  println \"b\"", "echo end" });
    // Nor is it silent if the end is missing for another reason.
    CHECK(textsAndNotices("let f () =\n  1 +")
          == Texts { "let f () =\n  1 +", "(line 2 belongs to the refused line 1 and did not run)" });
    // The mistake shows only when the quote ends far below.
    CHECK(textsAndNotices("echo it's; ! b\necho TRACE\necho don't; ! c\necho end")
          == Texts { "echo it's; ! b\necho TRACE\necho don't; ! c",
                     "(lines 2 to 3 belong to the refused line 1 and did not run)",
                     "echo end" });
}

TEST_CASE("PromptFeed: a name with a '", "[frontend][prompt][feed]")
{
    for (std::string const line: { "let x' = 1", "let f x' = x' + 1", "let y = 1 + x' * 2", "let f' x = x" })
    {
        CAPTURE(line);
        CHECK(textsAndNotices(line + "\necho end") == Texts { line, "echo end" });
        auto files = core::platform::testing::InMemoryFileSystem {};
        auto frontEnd = PromptFrontEnd { Catalogue::builtIn(), files, {} };
        auto const input = frontEnd.readLine(line, "/");
        REQUIRE(input.diagnostics().size() == 1);
        CHECK(input.status() == InputStatus::Faulty);
        CHECK(input.diagnostics().front().message == "names cannot have a '");
    }
}

TEST_CASE("PromptFeed: no marked command of a refused text runs", "[frontend][prompt][feed]")
{
    // Each `mark` is in a command that must not run.
    for (std::string const text: {
             "let a = [\n& echo mark\n& echo mark",
             "let a = [\n& echo mark\n& echo mark\n& echo mark",
             "let a = [|\n& echo mark\n& echo mark",
             "let a = (\n& echo mark\n& echo mark",
             "let a = ) {\n& echo mark\n& echo mark\n}",
             "let a = [\n& echo mark;\n& echo mark",
             "let a = [\n& echo mark &\n& echo mark",
             "let a = [\n  & echo mark\n  & echo mark",
             "let a = [\r\n& echo mark\r\n& echo mark\r",
             "& nowhere (1 +) &&\n& echo mark",
             "& nowhere (1 +) |\n& echo mark",
             "function foo\n& echo mark\n& echo mark\nend",
             "function foo\n& echo mark\n\n& echo mark\nend",
             "function foo\n& echo (mark)\n& echo mark\nend",
             "function foo {\n& echo mark\n\n& echo mark\n}",
             "function foo\n{\n& echo mark\n\n& echo mark\n}",
             "try\n& echo mark\n& echo mark\nwith _ -> ()",
             "try\n& echo mark\n\n& echo mark\nwith _ -> ()",
             "try\n& echo mark\nwith _ ->\n& echo mark",
             "try\n& echo mark\nfinally\n& echo mark",
             "try\n& echo mark\nwith\n| _ -> & echo mark\nfinally\n& echo mark",
             "try\n! echo\nfinally\n& echo mark",
             "try\n! echo\nwith _ ->\n& echo mark",
         })
    {
        CAPTURE(text);
        auto const isMark = [](std::string const& each) {
            return each.contains("mark") && !each.starts_with("faulty: ")
                   && !each.starts_with("incomplete: ");
        };
        auto const texts = textsOf(text + "\n\necho end");
        CAPTURE(texts);
        CHECK(std::ranges::none_of(texts, isMark));
        CHECK(texts.back() == "echo end");

        auto files = core::platform::testing::InMemoryFileSystem {};
        auto frontEnd = PromptFrontEnd { Catalogue::builtIn(), files, {} };
        auto line = frontEnd.readLine(text, "/");
        CHECK((line.status() == InputStatus::Faulty || line.status() == InputStatus::Incomplete));
        CHECK_FALSE(line.next(PartEnd::Succeeded, "/").value().has_value());
    }
}

TEST_CASE("PromptFeed: '&' in front of a command and behind one", "[frontend][prompt][feed]")
{
    for (std::string const text: { "sleep 5 &\n& echo x",
                                   "sleep 5 &\n  & echo x",
                                   "& sleep 5 &\n& echo x\n& echo y",
                                   "a & b\na & & b" })
    {
        CAPTURE(text);
        CHECK(textsOf(text) == (text | std::views::split('\n') | std::ranges::to<Texts>()));
    }
    // Between the elements of a list, a `;` is needed also here.
    std::string const list = "let a = [\n  (& echo x);\n  (& echo y)\n]";
    CHECK(textsOf(list + "\necho end") == Texts { list, "echo end" });
}

namespace
{

/// What "ran" of some lines.
struct Outcome
{
    std::string trees; ///< All trees, as text.

    /// @return The words such as `mark3` in the trees.
    [[nodiscard]] std::set<std::string> marks() const
    {
        auto found = std::set<std::string> {};
        constexpr auto Mark = std::string_view { "mark" };
        for (auto at = trees.find(Mark); at != std::string::npos; at = trees.find(Mark, at + 1))
            found.insert(trees.substr(at, trees.find_first_not_of("0123456789", at + Mark.size()) - at));
        return found;
    }
};

/// "Runs" a line as far as it does.
/// @return Its trees, as text; empty if it is refused.
std::string treesOf(PromptFrontEnd& frontEnd, std::string const& text)
{
    auto trees = std::string {};
    auto line = frontEnd.readLine(text, "/");
    while (auto const part = line.next(PartEnd::Succeeded, "/").value_or(std::nullopt))
    {
        trees += endo::typedtree::toText(part->tree);
        auto counted = std::vector<endo::typedtree::BindingId> {};
        for (auto const index: std::views::iota(std::size_t { 0 }, part->tree.bindings().size()))
            counted.push_back(static_cast<endo::typedtree::BindingId>(index));
        std::ignore = frontEnd.finished(part->session, counted, PartEnd::Succeeded);
    }
    return trees;
}

/// Reads lines one by one and "runs" them.
Outcome runLineByLine(std::string_view source)
{
    auto files = core::platform::testing::InMemoryFileSystem {};
    auto frontEnd = PromptFrontEnd { Catalogue::builtIn(), files, {} };
    auto feed = PromptFeed { frontEnd };
    auto outcome = Outcome {};
    auto const take = [&] {
        while (auto const item = feed.next())
            if (auto const* const text = std::get_if<FeedText>(&*item))
                outcome.trees += treesOf(frontEnd, text->text);
    };
    for (auto const line: source | std::views::split('\n'))
    {
        feed.add(line | std::ranges::to<std::string>());
        take();
    }
    feed.end();
    take();
    return outcome;
}

} // namespace

// What runs of a text line by line is never more than what runs of it pasted at once.
TEST_CASE("PromptFeed: no line of a refused text runs, line by line or pasted", "[frontend][prompt][feed]")
{
    for (auto const& sample: endo::frontend::testing::RefusedSamples)
    {
        auto const source = endo::frontend::testing::withMarks(sample.source);
        CAPTURE(source);
        auto files = core::platform::testing::InMemoryFileSystem {};
        auto frontEnd = PromptFrontEnd { Catalogue::builtIn(), files, {} };
        auto const pasted = Outcome { .trees = treesOf(frontEnd, source) }.marks();
        auto const typed = runLineByLine(source);
        CHECK(std::ranges::includes(pasted, typed.marks()));
        CHECK(typed.trees.contains("free") == source.contains("free"));
    }
}

TEST_CASE("PromptFeed: an empty line ends an operand that is missing", "[frontend][prompt][feed]")
{
    CHECK(textsAndNotices("let x = 1 +\n\n& echo a\n& echo b")
          == Texts { "let x = 1 +\n", "& echo a", "& echo b" });
    CHECK(textsAndNotices("let f () =\n    nosuch 1 +\n\nlet d = 1\n& echo b")
          == Texts { "let f () =\n    nosuch 1 +\n", "let d = 1", "& echo b" });
    // Without it, the next line is taken for the operand. The message is about that line.
    CHECK(textsAndNotices("let x = 1 +\n& echo a\n& echo b")
          == Texts { "let x = 1 +\n& echo a", "& echo b" });
    // Here it is about the first one, so the second is named.
    CHECK(textsAndNotices("println nosuch &&\n& echo a\n& echo b")
          == Texts { "println nosuch &&\n& echo a",
                     "(line 2 belongs to the refused line 1 and did not run)",
                     "& echo b" });
    // What is right goes on behind an empty line.
    CHECK(textsAndNotices("let x = 1 +\n\n    2\necho a").front() == "let x = 1 +\n\n    2");
}

TEST_CASE("PromptFeed: the lines of a here-document", "[frontend][prompt][feed]")
{
    if (testing::hasNoHereDocuments())
        return;
    // Only its end word ends it, whatever stands in its lines.
    CHECK(textsOf("cat <<EOF\necho a\n\n  let x =\n$HOME ( \"\nEOF\nprintln 1")
          == Texts { "cat <<EOF\necho a\n\n  let x =\n$HOME ( \"\nEOF", "println 1" });
    CHECK(textsOf("cat <<-EOF\n\ta\n\tEOF\nprintln 1") == Texts { "cat <<-EOF\n\ta\n\tEOF", "println 1" });
    // Two for one command are a mistake, but the lines of both belong to it.
    CHECK(textsOf("cat <<A <<B\nB\nA\nA\nB\nprintln 1")
          == Texts { "faulty: cat <<A <<B\nB\nA\nA\nB", "println 1" });
    CHECK(textsOf("cat <<'E F'\na\nE F\nprintln 1") == Texts { "cat <<'E F'\na\nE F", "println 1" });
    // A line that ends with `\` takes the next one along.
    CHECK(textsOf("cat <<EOF\na\\\nEOF\nEOF\nprintln 1")
          == Texts { "cat <<EOF\na\\\nEOF\nEOF", "println 1" });
    CHECK(textsOf("cat <<EOF\na\nprintln 1").front().starts_with("incomplete: "));
}

namespace
{

/// Counts how much text a PromptFeed has looked at.
class CountingReader final: public PromptTextReader
{
  public:
    /// @param reader Gives the answers; must outlive this object.
    explicit CountingReader(PromptTextReader const& reader) noexcept: _reader { reader } {}

    [[nodiscard]] PromptScope const& scope() const noexcept override { return _reader.scope(); }

    [[nodiscard]] PromptView look(std::string_view source) const override
    {
        _bytes += source.size();
        return _reader.look(source);
    }

    [[nodiscard]] bool goesOnWith(std::string_view source, std::string_view line) const override
    {
        _bytes += source.size() + line.size();
        return _reader.goesOnWith(source, line);
    }

    /// @return The bytes of all texts together.
    [[nodiscard]] std::size_t bytes() const noexcept { return _bytes; }

  private:
    PromptTextReader const& _reader;
    mutable std::size_t _bytes = 0; ///< Counting is no change of the answers.
};

} // namespace

TEST_CASE("PromptFeed: the lines of a here-document are looked at once", "[frontend][prompt][feed]")
{
    if (testing::hasNoHereDocuments())
        return;
    auto files = core::platform::testing::InMemoryFileSystem {};
    auto const frontEnd = PromptFrontEnd { Catalogue::builtIn(), files, {} };

    /// A here-document, right or refused, and what is given out before its text.
    struct Case
    {
        std::string_view start; ///< Its first line.
        std::size_t texts;      ///< How many texts are given out for it.
    };

    for (auto const& [start, expectedTexts]: {
             Case { .start = "cat <<EOF", .texts = 0 },
             Case { .start = "cat <<-'EOF' | sort", .texts = 0 },
             Case { .start = "cat <<A <<EOF", .texts = 0 },
             Case { .start = "! cat <<EOF", .texts = 1 },
         })
    {
        CAPTURE(start);
        auto const reader = CountingReader { frontEnd };
        auto feed = PromptFeed { reader };
        auto texts = std::size_t { 0 };
        auto const add = [&](std::string_view line) {
            feed.add(std::string { line });
            while (feed.next())
                ++texts;
        };
        add(start);
        auto const before = reader.bytes();
        for ([[maybe_unused]] auto const line: std::views::iota(0, 2'000))
            add("a line of text, with a \\ at its end \\");
        CHECK(reader.bytes() == before);
        CHECK(texts == expectedTexts);
    }
}

TEST_CASE("PromptFeed: a line like the end word goes on with a refused here-document",
          "[frontend][prompt][feed]")
{
    if (testing::hasNoHereDocuments())
        return;
    // Of two, the first word does not end the second text, and what follows is text again.
    CHECK(textsOf("! cat <<A <<B\nTRACE\nA\nTRACE\nA\nTRACE\nB\necho end")
          == Texts { "faulty: ! cat <<A <<B", "echo end" });
    // The word goes on in the next line, as in other shells.
    CHECK(textsOf("! cat <<A\\\nB\nTRACE\nAB\nA\necho end").front() == "faulty: ! cat <<A\\");
    // Here `<<` and its word stand in the text of another one.
    CHECK(textsOf("! cat <<A\ncat <<B\nB\nTRACE\nA\necho end") == Texts { "faulty: ! cat <<A", "echo end" });
}
