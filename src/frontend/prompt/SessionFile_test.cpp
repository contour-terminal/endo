// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <deque>
#include <format>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/prompt/TestFrontEnd.hpp>
#include <typedtree/Text.hpp>

using namespace endo::frontend;
using endo::frontend::testing::End;
using endo::frontend::testing::TestFrontEnd;

namespace
{

/// A front end that also reads session files.
struct TestFiles: TestFrontEnd
{
    std::string tree;                  ///< The tree of the last file, as text; empty if there was none.
    std::vector<std::string> messages; ///< What was said about the last file, with the lines.

    /// Reads a file and "runs" it.
    /// @param source The file.
    /// @param kind What kind of file it is.
    /// @param end How it ends.
    /// @return What does not run of it, as `2-3 faulty`, or that nothing of it runs.
    std::string runFile(std::string const& source, SessionFile kind = SessionFile::Init, End const& end = {})
    {
        auto input = frontEnd.readFile(source, "/home/init.endo", kind, Layer::Prompt);
        messages.clear();
        for (auto const& diagnostic: input.diagnostics())
            messages.push_back(std::format("{}: {}", diagnostic.range.line, diagnostic.message));
        auto text = std::string {};
        for (auto const& [range, reason]: input.leftOut())
            text += std::format("{}{}-{} {}",
                                text.empty() ? "" : ", ",
                                range.line,
                                range.endLine,
                                reason == LeftOutReason::Faulty ? "faulty" : "needs");
        tree.clear();
        auto part = input.next(PartEnd::Succeeded, folder);
        REQUIRE(part.has_value());
        CHECK(part->has_value() == (input.status() == InputStatus::Ready));
        if (!*part)
            return "nothing runs: " + text;
        CHECK(endo::frontend::testing::mistakesOf((*part)->tree).empty());
        tree = endo::typedtree::toText((*part)->tree);
        finish(**part, end);
        auto const rest = input.next(end.end, folder);
        CHECK((rest && !*rest));
        return text;
    }

    /// @return Whether the tree of the last file has some text.
    [[nodiscard]] bool runs(std::string_view text) const { return tree.contains(text); }
};

constexpr auto Failed = End { .end = PartEnd::Failed, .counted = {} };

} // namespace

TEST_CASE("Session files: init.endo", "[frontend][prompt][files]")
{
    auto test = TestFiles {};
    CHECK(test.runFile("uses process, state\n"
                       "let ll ...args = & ls -l ...args\n"
                       "let export EDITOR = \"nvim\"\n"
                       "let greet (name: str): str = $\"Hello {name}\"\n")
              .empty());
    CHECK(test.messages.empty());
    CHECK(test.runs("/home/init.endo"));
    CHECK(test.typeOf("greet") == "str -> str");
    CHECK(test.run("ll .git") == "1-8");
    CHECK(test.run("greet \"you\"") == "1-12");
    CHECK(test.run("echo $EDITOR") == "1-13");

    // The rules are those of files.
    CHECK(test.runFile("echo a\n") == "nothing runs: 1-1 faulty");
    CHECK(test.runFile("# nothing\n") == "nothing runs: ");
}

TEST_CASE("Session files: private names stay in the file", "[frontend][prompt][files]")
{
    auto test = TestFiles {};
    CHECK(test.runFile("let private a = 1\nlet f () = a\n").empty());
    CAPTURE(test.messages);
    CHECK(test.typeOf("a").empty());
    CHECK(test.typeOf("f") == "unit -> i64");
    CHECK(test.run("f ()") == "1-5");
}

TEST_CASE("Session files: a session file sees no names of the prompt", "[frontend][prompt][files]")
{
    auto test = TestFiles {};
    CHECK(test.run("let x = 1") == "1-10");
    CHECK(test.runFile("let y = x\n") == "nothing runs: 1-1 faulty");
    CHECK(test.runFile("let z = 1\n").empty());
    CHECK(test.runFile("let y = z\n") == "nothing runs: 1-1 faulty");
}

TEST_CASE("Session files: init.endo runs what is correct", "[frontend][prompt][files]")
{
    /// A file, and what does not run of it.
    struct Row
    {
        std::string_view source;
        std::string_view leftOut;
    };

    for (auto const& [source, leftOut]: {
             Row { "let a = 1 +\nlet b = a\nlet ok = 1\n", "1-1 faulty, 2-2 needs" },
             Row { "let a: i64 = \"x\"\nlet b = a\nlet c = b\nlet ok = 1\n",
                   "1-1 faulty, 2-2 needs, 3-3 needs" },
             // The first `x` does not step in for the second one.
             Row { "let x = 1\nlet y = x\nlet x = 1 +\nlet z = x\nlet ok = y\n", "3-3 faulty, 4-4 needs" },
             Row { "let a = (1\nlet ok = 1\n", "1-1 faulty" },
             Row { "let ok = 1\nlet a = [1; 2\n", "2-2 faulty" },
             Row { "import Nowhere\nlet a = Nowhere.f 1\nlet ok = 1\n", "1-1 faulty, 2-2 needs" },
             Row { "import Nowhere\nopen Nowhere\nlet a = f 1\nlet ok = 1\n",
                   "1-1 faulty, 2-2 needs, 3-3 needs" },
             Row { "open Nowhere\nlet ok = 1\n", "1-1 faulty" },
             Row { "let f () =\n    let a = nowhere\n    a\nlet ok = 1\n", "1-3 faulty" },
             Row { "nowhere nothing\nlet ok = 1\n", "1-1 faulty" },
             Row { "type P = { x: nowhere }\nlet p = { x = 1 }\nlet ok = 1\n", "1-1 faulty, 2-2 faulty" },
             Row { "let x = 1\nlet x = 1 +\nlet x = x + 1\nlet y = x\nlet ok = 1\n",
                   "2-2 faulty, 3-3 needs, 4-4 needs" },
             Row { "let x = 1\nlet x = 1 +\nlet x = 3\nlet y = x\nlet ok = y\n", "2-2 faulty" },
             Row { ")\nlet ok = 1\n", "1-1 faulty" },
             Row { "let ok = 1\n)\n", "2-2 faulty" },
         })
    {
        CAPTURE(source);
        auto test = TestFiles {};
        CHECK(test.runFile(std::string { source }) == leftOut);
        CAPTURE(test.messages);
        CHECK(test.typeOf("ok") == "i64");
        CHECK(test.messages.size() == static_cast<std::size_t>(std::ranges::count(leftOut, '-')));
    }
}

TEST_CASE("Session files: a name with a mistake is no program", "[frontend][prompt][files]")
{
    auto test = TestFiles {};
    CHECK(test.runFile("let deploy ...args = & nowhere (1 +\nlet ok = 1\n") == "1-1 faulty");
    CAPTURE(test.messages);
    CHECK(test.run("deploy").contains("its definition had a mistake"));
    CHECK(test.run("deploy .git --now").contains("its definition had a mistake"));
}

TEST_CASE("Session files: lines of an open text never run", "[frontend][prompt][files]")
{
    /// What stands in front of the marks, and what does not run.
    struct Row
    {
        std::string_view source;
        std::string_view leftOut;
    };

    for (auto const& [source, leftOut]: {
             Row { "& cat <<EOF\n& echo mark\nlet mark = 1\nEOF\nlet ok = 1\n", "1-4 faulty" },
             Row { "& cat <<'END'\n& echo mark\nEND\nlet ok = 1\n", "1-3 faulty" },
             Row { "cat <<EOF\n& echo mark\nEOF\nlet ok = 1\n", "1-3 faulty" },
             Row { "let ok = 1\nlet a = nowhere <<EOF\n& echo mark\nEOF\n", "2-4 faulty" },
             Row { "let a = (& cat <<EOF\n& echo mark\nEOF\n)?\nlet ok = 1\n", "1-3 faulty, 4-4 faulty" },
             Row { "if true; then\n& echo mark\nfi\nlet ok = 1\n", "1-3 faulty" },
         })
    {
        CAPTURE(source);
        auto test = TestFiles {};
        auto const result = test.runFile(std::string { source });
        CAPTURE(test.messages);
        CHECK(result == leftOut);
        CHECK_FALSE(test.runs("mark"));
        CHECK(test.typeOf("ok") == "i64");
    }

    // Without its end, it goes up to the end of the file.
    auto test = TestFiles {};
    CHECK(test.runFile("let ok = 1\n& cat <<EOF\n& echo mark\nlet a = 1\n") == "2-4 faulty");
    CHECK_FALSE(test.runs("mark"));
    CHECK(test.typeOf("a").empty());
    CHECK(test.typeOf("ok") == "i64");
}

TEST_CASE("Session files: only init.endo runs in part", "[frontend][prompt][files]")
{
    auto test = TestFiles {};
    for (auto const kind: { SessionFile::Sourced, SessionFile::Completer, SessionFile::DirectoryConfig })
        for (auto const* const mistake: { "let a = 1 +\n", "let a: i64 = \"x\"\n", "import Nowhere\n" })
        {
            CAPTURE(mistake);
            CHECK(test.runFile(std::format("let ok = 1\n{}", mistake), kind).starts_with("nothing runs: "));
            CHECK(test.typeOf("ok").empty());
            CHECK_FALSE(test.messages.empty());
        }
    CHECK(test.runFile("let ok = 1\n", SessionFile::Sourced).empty());
    CHECK(test.typeOf("ok") == "i64");
}

TEST_CASE("Session files: what counts after a failure", "[frontend][prompt][files]")
{
    auto const half = End { .end = PartEnd::Failed, .counted = { { "a" } } };
    auto const* const source = "let a = 1\nlet deploy ...args = & echo ...args\n";
    auto init = TestFiles {};
    CHECK(init.runFile(source, SessionFile::Init, half).empty());
    CHECK(init.typeOf("a") == "i64");
    CHECK(init.run("deploy").contains("its definition failed"));

    auto config = TestFiles {};
    CHECK(config.run("let a = true") == "1-13");
    CHECK(config.runFile(source, SessionFile::DirectoryConfig, half).empty());
    CHECK(config.typeOf("a") == "bool");
    CHECK(config.run("deploy a") == "1-9");

    auto completer = TestFiles {};
    CHECK(completer.runFile(source, SessionFile::Completer).empty());
    CHECK(completer.frontEnd.scope().names().empty());
    CHECK(completer.run("deploy a", { Failed }) == "1-9");
}
