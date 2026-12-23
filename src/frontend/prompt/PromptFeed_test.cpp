// SPDX-License-Identifier: Apache-2.0
#include <core/platform/testing/InMemoryFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/prompt/Prompt.hpp>
#include <frontend/prompt/PromptFeed.hpp>

using namespace endo::frontend;

namespace
{

using Texts = std::vector<std::string>;

/// @param input Lines that come one by one.
/// @return The texts that are given out, with `faulty: ` or `incomplete: ` in front of those that do not run.
Texts textsOf(std::string_view input)
{
    auto files = core::platform::testing::InMemoryFileSystem {};
    auto frontEnd = PromptFrontEnd { Catalogue::builtIn(), files, {} };
    auto feed = PromptFeed { frontEnd };
    auto texts = Texts {};
    auto const take = [&] {
        while (auto const text = feed.next())
        {
            auto line = frontEnd.readLine(*text, "/");
            auto const status = line.status();
            texts.push_back((status == InputStatus::Faulty       ? "faulty: "
                             : status == InputStatus::Incomplete ? "incomplete: "
                                                                 : "")
                            + *text);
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
    // Each block stands between two commands, and is given out as it is.
    for (std::string const block: {
             "if a > 5 then\n    println \"big\"\nelse\n    println \"small\"",
             "if a > 5 then\n  println \"big\"\nelif a > 2 then\n  println \"middle\"\nelse\n  println "
             "\"small\"",
             "match a with\n| 1 -> println \"one\"\n| 2 -> println \"two\"\n| _ -> println \"more\"",
             "match a with\n| 1 ->\n  println \"one\"\n| _ ->\n  println \"more\"",
             "try\n  println ((File.readAll \"a\")?)\nwith\n| _ -> println \"b\"",
             "try\n  println \"a\"\nfinally\n  println \"b\"",
             "let rec even (n: i64): bool =\n  n == 0 || odd (n - 1)\nand odd (n: i64): bool =\n  n != 0 && "
             "even (n - 1)",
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
             Refused { "! touch a \\\nTRACE", "! touch a \\" },
             Refused { "! touch a \\\nb \\\nTRACE", "! touch a \\" },
             Refused { "! sort <<X\nTRACE\n\n  TRACE\nX", "! sort <<X" },
             Refused { "! sort <<'X'\nTRACE\nX", "! sort <<'X'" },
             Refused { "! sort <<-X\nTRACE\n\tX", "! sort <<-X" },
             Refused { "! cat <<A <<B\nTRACE\nA\nTRACE\nB", "! cat <<A <<B" },
             Refused { "echo a; ! cat <<A; echo b\nTRACE\nA", "echo a; ! cat <<A; echo b" },
             Refused { "! cat <<A \\\n  -n\nTRACE\nA", "! cat <<A \\" },
             Refused { "! echo \"a\nTRACE\n\"", "! echo \"a" },
             Refused { "! echo 'a\nTRACE\n'", "! echo 'a" },
             Refused { "let x = ) + [\nTRACE\n]", "let x = ) + [" },
             Refused { "! a (* b\nTRACE\n*)", "! a (* b" },
             Refused { "! a &&\nTRACE", "! a &&" },
             Refused { "! a\n|| TRACE\n&& TRACE", "! a" },
             Refused { "for x in a b; do\nTRACE\ndone", "for x in a b; do" },
             Refused { "if [ -f a ]; then\nTRACE\nelse\nTRACE\nfi", "if [ -f a ]; then" },
             // The mistake is found by the checks, and the end is still missing.
             Refused { "println nosuch; echo \"a\nTRACE\n\"", "println nosuch; echo \"a" },
         })
    {
        CAPTURE(text);
        CHECK(textsOf("echo start\n" + text + "\necho end")
              == Texts { "echo start", "faulty: " + givenOut, "echo end" });
        CHECK(textsOf(text) == Texts { "faulty: " + givenOut });
    }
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
