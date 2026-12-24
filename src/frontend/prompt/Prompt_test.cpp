// SPDX-License-Identifier: Apache-2.0
#include <core/platform/testing/InMemoryFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <deque>
#include <format>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/TestLowering.hpp>
#include <frontend/prompt/Prompt.hpp>
#include <typedtree/Text.hpp>

using namespace endo::frontend;

namespace
{

/// How a part ends that a test "runs".
struct End
{
    PartEnd end = PartEnd::Succeeded; ///< How it ends.
    /// Which of its exported names count; nothing for all of them if it succeeds, and none otherwise.
    std::optional<std::vector<std::string>> counted;
    bool isLost = false; ///< Whether the tree could not run at all.
};

/// A front end over an empty file system.
struct TestFrontEnd
{
    core::platform::testing::InMemoryFileSystem files;
    PromptFrontEnd frontEnd { Catalogue::builtIn(), files, {} };
    std::vector<std::string> sessions;             ///< The names of all trees that were given out.
    std::vector<std::string> released;             ///< What was released, as `session:1.x`.
    std::optional<endo::typedtree::Tree> lastTree; ///< The tree that was given out last.

    /// Says that a part has run.
    void finish(PromptPart const& part, End const& end)
    {
        using endo::typedtree::BindingId;
        auto counted = std::vector<BindingId> {};
        for (auto const& [index, name]: std::views::enumerate(endo::typedtree::exportNamesOf(part.tree)))
            if (name
                && (end.counted ? std::ranges::contains(*end.counted, *name) : end.end == PartEnd::Succeeded))
                counted.push_back(BindingId { static_cast<std::uint32_t>(index) });
        auto const result = end.isLost ? std::nullopt : std::optional { counted };
        for (auto const& each: frontEnd.finished(part.session, result, end.end))
            released.push_back(std::format("{}.{}", each.session, each.name));
    }

    /// Reads a line and "runs" it.
    /// @param line The line.
    /// @param ends How its parts end, in order. All others succeed.
    /// @return For each part that ran its place and that of its end, as `1-3`; or the message if there is an
    ///         error, with `line: ` in front if nothing ran. Separated by `, `.
    std::string run(std::string const& line, std::deque<End> ends = {})
    {
        auto input = frontEnd.readLine(line, "/");
        auto text = std::string {};
        auto const add = [&](std::string const& each) {
            text += std::format("{}{}", text.empty() ? "" : ", ", each);
        };
        if (input.status() != InputStatus::Ready)
        {
            for (auto const& diagnostic: input.diagnostics())
                add("line: " + diagnostic.message);
            auto const nothing = input.next(PartEnd::Succeeded, "/");
            CHECK((nothing && !*nothing));
            return text;
        }
        auto last = PartEnd::Succeeded;
        while (true)
        {
            auto part = input.next(last, "/");
            if (!part)
            {
                for (auto const& diagnostic: part.error())
                    add(diagnostic.message);
                last = PartEnd::Failed;
                continue;
            }
            if (!*part)
                return text;
            CHECK(testing::mistakesOf((*part)->tree).empty());
            CHECK((*part)->tree.sessionName() == (*part)->session);
            CHECK_FALSE(std::ranges::contains(sessions, (*part)->session));
            sessions.push_back((*part)->session);
            add(std::format("{}-{}", (*part)->range.column, (*part)->range.endColumn));
            auto end = End {};
            if (!ends.empty())
            {
                end = ends.front();
                ends.pop_front();
            }
            finish(**part, end);
            last = end.end;
            lastTree = std::move((*part)->tree);
        }
    }

    /// @return The type of a name in scope; empty if there is none.
    [[nodiscard]] std::string typeOf(std::string_view name) const
    {
        for (auto const& each: frontEnd.scope().names())
            if (each.name == name)
                return each.type;
        return {};
    }
};

constexpr auto Failed = End { .end = PartEnd::Failed, .counted = std::nullopt };
constexpr auto Stopped = End { .end = PartEnd::Stopped, .counted = std::nullopt };
constexpr auto NoX = "'x' has no value, since the command that defines it did not run";

} // namespace

TEST_CASE("Prompt: an input without content", "[frontend][prompt][interface]")
{
    auto test = TestFrontEnd {};
    for (auto const* const source: { "", "  ", "\t\r\n", "# a", "  # a\n\n# b" })
    {
        CAPTURE(source);
        auto input = test.frontEnd.readLine(source, "/");
        CHECK(input.status() == InputStatus::Empty);
        CHECK(input.diagnostics().empty());
        CHECK(input.leftOut().empty());
        CHECK(input.neededFiles().empty());

        auto const part = input.next(PartEnd::Succeeded, "/");
        REQUIRE(part.has_value());
        CHECK_FALSE(part->has_value());

        CHECK(test.frontEnd.look(source).status() == InputStatus::Empty);
    }
}

TEST_CASE("Prompt: a file cannot be read yet", "[frontend][prompt][interface]")
{
    auto test = TestFrontEnd {};
    auto const file = test.frontEnd.readFile("x", "/a.endo", SessionFile::Init, Layer::Prompt);
    CHECK(file.status() == InputStatus::Faulty);
    REQUIRE(file.diagnostics().size() == 1);
    CHECK(file.diagnostics().front().message == "not supported yet");
    CHECK(file.diagnostics().front().file == "/a.endo");
}

TEST_CASE("Prompt: the part around a place", "[frontend][prompt][interface]")
{
    auto const test = TestFrontEnd {};
    for (auto const* const source: { "", "  ", "# a" })
    {
        CAPTURE(source);
        CHECK_FALSE(test.frontEnd.examine(source, {}, "/").has_value());
    }
    CHECK(test.frontEnd.examine("x", { .line = 1, .column = 2 }, "/").has_value());
    CHECK(test.frontEnd.scope().names().empty());
}

TEST_CASE("Prompt: a directory config that does not exist", "[frontend][prompt][interface]")
{
    auto const test = TestFrontEnd {};
    auto const files = test.frontEnd.configFiles("/none.endo");
    REQUIRE_FALSE(files.has_value());
    CHECK(files.error().starts_with("cannot read '/none.endo': "));

    auto const names = test.frontEnd.definedNames({});
    REQUIRE_FALSE(names.has_value());
    CHECK(names.error() == "there is no config to look at");
}

TEST_CASE("Prompt: layers, and sessions that define nothing", "[frontend][prompt][interface]")
{
    auto test = TestFrontEnd {};
    auto const first = test.frontEnd.openLayer();
    auto const second = test.frontEnd.openLayer();
    CHECK(first != second);
    CHECK(first != Layer::Prompt);
    CHECK(second != Layer::Prompt);
    CHECK(test.frontEnd.closeLayer(first).empty());

    CHECK(test.frontEnd.finished("session:1", std::nullopt, PartEnd::Failed).empty());
    CHECK(test.frontEnd.finished("session:1", std::vector<endo::typedtree::BindingId> {}, PartEnd::Succeeded)
              .empty());
    CHECK_FALSE(test.frontEnd.sourceOf("session:1").has_value());
    CHECK(test.frontEnd.scope().names().empty());
    CHECK(test.frontEnd.scope().meaningOf("x").kind == syntax::WordKind::Unknown);
}

TEST_CASE("Prompt: lines that run", "[frontend][prompt][input]")
{
    auto test = TestFrontEnd {};
    CHECK(test.run("ls | head -n 3 && echo done") == "1-15, 19-28");
    CHECK(test.run("let x = 1") == "1-10");
    CHECK(test.typeOf("x") == "i64");
    CHECK(test.run("x + 1") == "1-6");
    REQUIRE(test.lastTree.has_value());
    CHECK(endo::typedtree::toText(*test.lastTree).contains("session:3"));
    CHECK(test.run("let y = 1; y + 1") == "1-10, 12-17");
    CHECK(test.run("let f a = a + x; f 3") == "1-16, 18-21");
    CHECK(test.run("let mut n = 1\nn <- 2\nn") == "1-14, 1-7, 1-2");
}

TEST_CASE("Prompt: '&&', '||' and ';' between parts", "[frontend][prompt][input]")
{
    auto test = TestFrontEnd {};
    CHECK(test.run("echo a && echo b || echo c") == "1-7, 11-17");
    CHECK(test.run("echo a && echo b || echo c", { Failed }) == "1-7, 21-27");
    CHECK(test.run("echo a && echo b || echo c", { {}, Failed }) == "1-7, 11-17, 21-27");
    CHECK(test.run("echo a || echo b && echo c") == "1-7, 21-27");
    CHECK(test.run("echo a; echo b", { Failed }) == "1-7, 9-15");
    CHECK(test.run("echo a; echo b\necho c", { Stopped }) == "1-7");
}

TEST_CASE("Prompt: a line with a mistake does not run", "[frontend][prompt][input]")
{
    auto test = TestFrontEnd {};
    for (auto const* const line:
         { "echo a; let y = (1 +)", "echo a; 1 + \"b\"", "let z = 1; z + none", "let q = 1; q foo" })
    {
        CAPTURE(line);
        CHECK(test.run(line).starts_with("line: "));
        CHECK(test.frontEnd.look(line).status() == InputStatus::Faulty);
    }
    CHECK(test.sessions.empty());
    CHECK(test.frontEnd.scope().names().empty());
    for (auto const* const line:
         { "echo a &&", "echo a; let y = (1 +", "echo a; if true then", "ls |", "(* a", "ls; (* a" })
    {
        CAPTURE(line);
        CHECK(test.frontEnd.readLine(line, "/").status() == InputStatus::Incomplete);
        CHECK(test.frontEnd.look(line).status() == InputStatus::Incomplete);
    }
    for (auto const* const line: { "// a", "(* a *)" })
    {
        CAPTURE(line);
        CHECK(test.frontEnd.readLine(line, "/").status() == InputStatus::Empty);
    }
}

TEST_CASE("Prompt: a block that can go on", "[frontend][prompt][input]")
{
    auto test = TestFrontEnd {};
    std::ignore = test.run("let a = 100");
    for (std::string const line: { "if a > 5 then\n  println \"big\"",
                                   "echo a\nif a > 5 then\n  println \"big\"",
                                   "let f x =\n  x + 1",
                                   "match a with\n| 1 -> 2\n| _ -> 3" })
    {
        CAPTURE(line);
        CHECK(test.frontEnd.look(line).status() == InputStatus::Open);
        CHECK(test.frontEnd.readLine(line, "/").status() == InputStatus::Open);
        CHECK(test.frontEnd.look(line + "\n").status() == InputStatus::Ready);
        CHECK(test.frontEnd.look(line + "\n  ").status() == InputStatus::Ready);
        auto input = test.frontEnd.readLine(line, "/");
        auto const part = input.next(PartEnd::Succeeded, "/");
        CHECK((part && *part));
    }
    for (auto const* const line: { "if a > 5 then println \"big\"",
                                   "echo a\n  echo b",
                                   "let xs = [\n  1\n]",
                                   "if a > 5 then\n  println \"big\"\nelse println \"small\"" })
    {
        CAPTURE(line);
        CHECK(test.frontEnd.look(line).status() == InputStatus::Ready);
    }
    // An arm is missing, which the next line can bring.
    constexpr auto Half = "match a with\n| 1 -> 2";
    CHECK(test.frontEnd.look(Half).status() == InputStatus::Open);
    CHECK(test.frontEnd.readLine(Half, "/").status() == InputStatus::Faulty);
}

TEST_CASE("Prompt: whether a line belongs to the text above it", "[frontend][prompt][input]")
{
    auto test = TestFrontEnd {};
    auto const belongs = [&](std::string_view source, std::string_view line) {
        return test.frontEnd.goesOnWith(source, line);
    };
    constexpr auto Choice = "if true then\n  echo a";
    for (auto const* const line: { "else", "elif false then", "  & echo b", "", "  ", "# note" })
    {
        CAPTURE(line);
        CHECK(belongs(Choice, line));
    }
    for (auto const* const line: { "echo b", "let x = 1", "| 1 -> 2", "with", "and f x = 1", ")", "fi" })
    {
        CAPTURE(line);
        CHECK_FALSE(belongs(Choice, line));
    }
    for (auto const* const line: { "]", "}", "= 1" })
    {
        CAPTURE(line);
        CHECK_FALSE(belongs(Choice, line));
    }
    // Only that line is wrong.
    CHECK(test.frontEnd.look("if true then\n  & echo a\n)").diagnostics().front().range.line == 3);
    CHECK(belongs("let y = (\n  if true then 1\n  else\n    2", ")"));
    CHECK(belongs("match 1 with\n| 1 -> 2", "| _ -> 3"));
    CHECK(belongs("let rec f (x: i64): i64 =\n  x", "and g (x: i64): i64 = f x"));
    CHECK(belongs("try\n  1", "with"));
    CHECK(belongs("let xs = [\n  1", "]"));
    CHECK_FALSE(belongs("echo a", "  echo b"));
    // Behind a mistake
    CHECK(belongs("if true then\n  let = 3", "  echo b"));
    CHECK(belongs("if true then\n  let = 3", "else"));
    CHECK_FALSE(belongs("if true then\n  let = 3", "echo b"));
}

TEST_CASE("Prompt: a name whose definition did not run is an error", "[frontend][prompt][input]")
{
    auto test = TestFrontEnd {};
    REQUIRE(test.run("let x = \"old\"") == "1-14");

    SECTION("it was skipped")
    {
        CHECK(test.run("false && let x = 2; x", { Failed }) == std::format("1-6, {}", NoX));
    }
    SECTION("it failed")
    {
        CHECK(test.run("let x = 2; echo a; x", { Failed }) == std::format("1-10, 12-18, {}", NoX));
    }
    SECTION("its tree could not run")
    {
        CHECK(test.run("let x = 2; x", { { .end = PartEnd::Failed, .counted = {}, .isLost = true } })
              == std::format("1-10, {}", NoX));
    }
    SECTION("a definition from it is missing, too")
    {
        CHECK(test.run("false && let x = 2; let y = x; y", { Failed }) == std::format("1-6, {}", NoX));
        CHECK(test.run("y") == "line: 'y' is not defined, since its definition had a mistake");
    }
    SECTION("in a function, and as the start of a command")
    {
        CHECK(test.run("false && let x = 2; let f a = a + x", { Failed }) == std::format("1-6, {}", NoX));
        CHECK(test.run("false && let ls () = 2; ls", { Failed })
              == "1-6, 'ls' has no value, since the command that defines it did not run");
    }
    SECTION("a newer definition counts")
    {
        CHECK(test.run("false && let x = 2; let x = 3; x + 1", { Failed }) == "1-6, 21-30, 32-37");
        CHECK(test.typeOf("x") == "i64");
        return;
    }
    // Later lines see the older one again, and nothing that did not run is ever released.
    CHECK(test.typeOf("x") == "str");
    CHECK(test.run("x") == "1-2");
    CHECK(test.typeOf("y").empty());
    CHECK(test.released.empty());
}

TEST_CASE("Prompt: a variable of the environment whose definition did not run", "[frontend][prompt][input]")
{
    auto test = TestFrontEnd {};
    REQUIRE(test.run("let export X = \"old\"") == "1-21");
    constexpr auto Missing = "'X' has no value, since the command that defines it did not run";
    for (std::string const use:
         { "echo $X", "echo ${X}", "echo \"in $X\"", "echo a$X", "let y = $X", "$X |> println" })
    {
        CAPTURE(use);
        CHECK(test.run("false && let export X = \"b\"; " + use, { Failed })
              == std::format("1-6, {}", Missing));
        CHECK(test.run("let export X = \"b\"; " + use, { Failed }) == std::format("1-19, {}", Missing));
        // The older value is there again.
        CHECK_FALSE(test.run(use).contains("X"));
    }
    CHECK(test.run("false && let export NEW = \"b\"; echo $NEW", { Failed })
          == "1-6, 'NEW' has no value, since the command that defines it did not run");
    CHECK(test.run("false || let export X = \"b\"; echo $X", { Failed }) == "1-6, 10-28, 30-37");
}

TEST_CASE("Prompt: parts behind one that can change the names", "[frontend][prompt][input]")
{
    auto test = TestFrontEnd {};
    // Behind such a part, what the checks find counts only when the line gets there.
    REQUIRE(test.run("let f () = & cd a") == "1-18");
    REQUIRE(test.run("let g () = f ()") == "1-16");
    REQUIRE(test.run("let h () = 1") == "1-13");
    for (std::string const first: { "cd a", "& cd a", "f ()", "f", "g ()", "g && f" })
    {
        CAPTURE(first);
        for (std::string const joiner: { "; ", "\n", " && " })
        {
            auto const text = test.run(first + joiner + "echo b" + joiner + "println nosuch; echo c");
            CHECK(text.ends_with(", unknown name 'nosuch'"));
            CHECK_FALSE(text.contains("line: "));
        }
        CHECK(test.run(first + "; let y = (1 +)").starts_with("line: "));
    }
    CHECK(test.run("if true then & cd a; println nosuch") == "1-20, unknown name 'nosuch'");
    // These change nothing.
    for (std::string const first: { "h ()", "let k () = & cd a", "echo cd" })
    {
        CAPTURE(first);
        CHECK(test.run(first + "; println nosuch") == "line: unknown name 'nosuch'");
    }
    // The function of the same line counts, too.
    CHECK_FALSE(test.run("let k () = & cd a; k (); println nosuch").starts_with("line: "));
}

TEST_CASE("Prompt: each part is read from the whole line", "[frontend][prompt][input]")
{
    auto test = TestFrontEnd {};
    // What looks like the start of a part, but is text, never becomes one.
    CHECK(test.run("echo \"a; b\"; echo 'c && d' && echo \"e\nf\"; echo g") == "1-12, 14-27, 31-3, 5-11");
    CHECK(test.run("echo ä; echo 😀 || echo c; echo d") == "1-7, 9-15, 27-33");
    CHECK(test.run("\techo a;\techo b\r\necho c\r") == "2-8, 10-16, 1-7");
    CHECK(test.run("echo a # b; c\necho d # (* e; *)\n// g\necho h") == "1-7, 1-7, 1-7");
    CHECK(test.run("echo $(echo a) \"$(echo b)\"; echo c") == "1-27, 29-35");
    CHECK(test.run("if true then\n  & echo a\nelse\n  & echo b\necho c; echo d") == "1-11, 1-7, 9-15");
    CHECK(test.run("ls |\n  head -n 1\n&& echo a\n|| echo b") == "1-12, 4-10");
    // A definition decides how the next part is read, also one that is skipped.
    CHECK(test.run("let f a = a; f 3 && echo b").starts_with("line: a value of type i64"));
    CHECK(test.run("let v = 1; v && echo b").starts_with("line: a value of type i64"));
    CHECK(test.run("true || let w = 1; w", {})
          == "1-5, 'w' has no value, since the command that defines it did not run");
}

TEST_CASE("Prompt: a function that nothing names holds on to a value", "[frontend][prompt][input]")
{
    auto test = TestFrontEnd {};
    CHECK(test.run("let t = 1; let fs = [fun () -> t]; let t = 2") == "1-10, 12-34, 36-45");
    CHECK(test.released.empty());
    std::ignore = test.run("let u = 1; let g () = u",
                           { {}, { .end = PartEnd::Failed, .counted = {}, .isLost = true } });
    std::ignore = test.run("let u = 2");
    // The tree that could not run is noted as well: nothing is known about how far it came.
    CHECK(test.released.empty());
}

TEST_CASE("Prompt: a property counts under one name", "[frontend][prompt][input]")
{
    auto test = TestFrontEnd {};
    CHECK(test.run("let mut n = 0; let p with set v = n <- v; p <- 3; n") == "1-14, 16-41, 43-49, 51-52");
    CHECK(test.run("let q with get () = n and set v = n <- v; q <- q + 1") == "1-41, 43-53");
}

TEST_CASE("Prompt: a type whose definition did not run is an error", "[frontend][prompt][input]")
{
    auto test = TestFrontEnd {};
    REQUIRE(test.run("type T = | Old | A") == "1-19");
    CHECK(test.run("false && type T = | New | A; let f (t: T) = 1", { Failed })
          == "1-6, 'T' is not defined, since the command that defines it did not run");
    CHECK(test.run("false && type T = | New | A; A", { Failed })
          == "1-6, 'A' is not defined, since the command that defines it did not run");
    CHECK(test.run("Old == A") == "1-9");
}

TEST_CASE("Prompt: what counts after a run", "[frontend][prompt][input]")
{
    auto test = TestFrontEnd {};
    SECTION("nothing")
    {
        CHECK(test.run("let a = 1", { { .end = PartEnd::Failed, .counted = {}, .isLost = true } }) == "1-10");
        CHECK(test.run("let a = 1", { Failed }) == "1-10");
        CHECK(test.frontEnd.scope().names().empty());
        CHECK_FALSE(test.frontEnd.sourceOf(test.sessions.back()).has_value());
    }
    SECTION("one of two")
    {
        CHECK(test.run("let (a, b) = (1, \"b\")",
                       { { .end = PartEnd::Failed, .counted = std::vector<std::string> { "a" } } })
              == "1-22");
        CHECK(test.typeOf("a") == "i64");
        CHECK(test.typeOf("b").empty());
        auto const source = test.frontEnd.sourceOf(test.sessions.back());
        REQUIRE(source.has_value());
        CHECK(source->text == "let (a, b) = (1, \"b\")");
        CHECK(source->file.empty());
    }
    SECTION("types, if the tree ran")
    {
        CHECK(test.run("type T = { x: i64 }", { Failed }) == "1-20");
        CHECK(test.run("type U = { x: i64 }", { { .end = PartEnd::Failed, .counted = {}, .isLost = true } })
              == "1-20");
        REQUIRE(test.frontEnd.scope().names().size() == 1);
        CHECK(test.frontEnd.scope().names().front().name == "T");
    }
}

TEST_CASE("Prompt: the source of a tree that runs", "[frontend][prompt][input]")
{
    auto test = TestFrontEnd {};
    auto input = test.frontEnd.readLine("echo a; echo b", "/");
    auto const part = input.next(PartEnd::Succeeded, "/");
    REQUIRE((part && *part));
    auto const source = test.frontEnd.sourceOf((*part)->session);
    REQUIRE(source.has_value());
    CHECK(source->text == "echo a; echo b");
    test.finish(**part, {});
    CHECK_FALSE(test.frontEnd.sourceOf((*part)->session).has_value());
}

TEST_CASE("Prompt: what the engine can drop", "[frontend][prompt][input]")
{
    auto test = TestFrontEnd {};
    std::ignore = test.run("let x = 1; let x = 2");
    CHECK(test.released == std::vector<std::string> { "session:1.x" });
    test.released.clear();
    std::ignore = test.run("let y = 1; let f () = y; let y = 2");
    CHECK(test.released.empty());
}

TEST_CASE("Prompt: a mistake that is found late ends the line", "[frontend][prompt][input]")
{
    auto test = TestFrontEnd {};
    for (std::string const joiner: { " || ", " && ", "; ", "\n" })
    {
        CAPTURE(joiner);
        CHECK(test.run("cd /; println nosuch" + joiner + "echo fallback") == "1-5, unknown name 'nosuch'");
        CHECK(test.run("cd / && 1 + \"b\"" + joiner + "echo a; echo b || echo c").starts_with("1-5, "));
    }
    // What is skipped is no mistake: its names could come from the folder.
    CHECK(test.run("cd / && println nosuch || echo fallback", { Failed }) == "1-5, 27-40");
    CHECK(test.sessions.size() == 10);
}

TEST_CASE("Prompt: '!' in front of a name is a mistake", "[frontend][prompt][input]")
{
    auto test = TestFrontEnd {};
    std::ignore = test.run("let ok = true");
    auto const ran = test.sessions.size();
    for (std::string const line: { "!ok || echo a",
                                   "!ok && echo a",
                                   "!ok; echo a",
                                   "echo a; !ok",
                                   "true && !ok || echo a",
                                   "ok && !ok",
                                   "!nosuch || echo a",
                                   "!./run || echo a",
                                   "!(ok) || echo a",
                                   "& !ok || echo a",
                                   "cd /; !ok || echo a" })
    {
        CAPTURE(line);
        CHECK(test.run(line).starts_with("line: '!' does not negate a "));
    }
    CHECK(test.sessions.size() == ran);
    auto const input = test.frontEnd.readLine("!ok || echo a", "/");
    REQUIRE(input.diagnostics().size() == 1);
    CHECK(input.diagnostics().front().hint == "write not ok");
}

TEST_CASE("Prompt: a name whose definition failed is no program", "[frontend][prompt][input]")
{
    auto test = TestFrontEnd {};
    constexpr auto Mistake = "line: 'ok' is not defined, since its definition had a mistake";
    constexpr auto LineMistake = "line: 'ok' is not defined, since the line that defines it had a mistake";
    constexpr auto Failure = "line: 'ok' is not defined, since its definition failed";

    /// A line that should define `ok`, and how its parts end.
    struct Attempt
    {
        std::string line;
        std::deque<End> ends;
        std::string message;
    };

    for (auto const& [line, ends, message]: {
             Attempt { "let ok = 10 / 0", { Failed }, Failure },
             Attempt { "let ok = 10 / 0", { Stopped }, Failure },
             Attempt { "let ok = 1", { { .end = PartEnd::Failed, .counted = {}, .isLost = true } }, Failure },
             Attempt { "let (a, ok) = (1, 2)", { Failed }, Failure },
             Attempt { "let ok = nosuch", {}, Mistake },
             Attempt { "let ok dir = 1 + \"a\"", {}, Mistake },
             Attempt { "let ok = )", {}, Mistake },
             Attempt { "let ok = (1 +\n", {}, Mistake },
             Attempt { "echo a; let ok = )", {}, Mistake },
             Attempt { "let ok = 1; println nosuch", {}, LineMistake },
             Attempt { "println nosuch; let ok = 1", {}, LineMistake },
             Attempt { "echo ); let ok = 1", {}, LineMistake },
             Attempt { "cd /; let ok = nosuch", {}, Mistake },
             Attempt { "cd /; println nosuch; let ok = 1", {}, LineMistake },
         })
    {
        CAPTURE(line);
        auto fresh = TestFrontEnd {};
        std::ignore = fresh.run(line, ends);
        auto const ran = fresh.sessions.size();
        for (std::string const use: { "ok",
                                      "ok || echo WRONG",
                                      "ok -f x || echo WRONG",
                                      "ok build",
                                      "ok-1",
                                      "ok.size",
                                      "ok |> println",
                                      "ok | cat",
                                      "echo a; ok",
                                      "true && ok",
                                      "println ok",
                                      "let a = ok 1",
                                      "echo $(ok)" })
        {
            CAPTURE(use);
            CHECK(fresh.run(use) == message);
            CHECK(fresh.frontEnd.look(use).status() == InputStatus::Faulty);
        }
        CHECK(fresh.sessions.size() == ran);
        // Other words are programs as before, and so is what a `&` marks.
        for (std::string const use:
             { "ok-tool a", "./ok", "ok/run", "echo ok", "& ok build", "\"ok\" build" })
        {
            CAPTURE(use);
            CHECK_FALSE(fresh.run(use).contains("line: "));
        }
        CHECK(fresh.run("let ok = 1; ok + 1") == "1-11, 13-19");
        CHECK(fresh.run("ok") == "1-3");
    }
    SECTION("the hint names the program")
    {
        std::ignore = test.run("let ok = nosuch");
        auto const input = test.frontEnd.readLine("ok -f x", "/");
        REQUIRE(input.diagnostics().size() == 1);
        CHECK(input.diagnostics().front().hint == "write it again, or & ok for a program of that name");
    }
    SECTION("an older definition is seen again")
    {
        std::ignore = test.run("let ok = 1");
        std::ignore = test.run("let ok = 10 / 0", { Failed });
        std::ignore = test.run("let ok = nosuch");
        CHECK(test.run("ok") == "1-3");
    }
    SECTION("a built-in command is not the older definition, but a function of the library is")
    {
        std::ignore = test.run("let ls ...args = nosuch");
        std::ignore = test.run("let println x = nosuch");
        CHECK(test.run("ls") == "line: 'ls' is not defined, since its definition had a mistake");
        CHECK(test.run("ls src") == "line: 'ls' is not defined, since its definition had a mistake");
        CHECK(test.run("& ls") == "1-5");
        CHECK(test.run("println 1") == "1-10");
    }
    SECTION("what was skipped, and what only looks like a definition, changes nothing")
    {
        std::ignore = test.run("false && let cat ...args = & bat ...args", { Failed });
        std::ignore = test.run("type grep");
        CHECK(test.run("cat a") == "1-6");
        CHECK(test.run("grep a b") == "1-9");
    }
    SECTION("a line that is only incomplete, and one that is looked at")
    {
        CHECK(test.frontEnd.readLine("let ok = (1 +", "/").status() == InputStatus::Incomplete);
        CHECK(test.frontEnd.look("let ok = nosuch").status() == InputStatus::Faulty);
        CHECK(test.run("ok") == "1-3");
    }
}

TEST_CASE("Prompt: nothing of a text with a mistake runs, however it is divided", "[frontend][prompt][input]")
{
    auto test = TestFrontEnd {};
    for (std::string const text: { "! touch a \\\necho TRACE",
                                   "echo a; ! sort <<X; echo b\necho TRACE\nX\necho c",
                                   "echo a\n! sort <<'X'\necho TRACE\nX",
                                   "for x in a b; do\necho TRACE\ndone",
                                   "echo a && ! echo \"b\necho TRACE\n\"" })
    {
        CAPTURE(text);
        CHECK(test.run(text).starts_with("line: "));
    }
    CHECK(test.sessions.empty());
}

TEST_CASE("Prompt: what only a released function used is released", "[frontend][prompt][input]")
{
    auto test = TestFrontEnd {};
    using Texts = std::set<std::string>;
    auto const releasedBy = [&](std::string const& line) {
        CHECK_FALSE(test.run(line).contains("line: "));
        return std::exchange(test.released, {}) | std::ranges::to<Texts>();
    };
    SECTION("again and again")
    {
        std::ignore = releasedBy("let s = \"a\"");
        std::ignore = releasedBy("let f () = s");
        for (auto const count: std::views::iota(0, 5))
        {
            auto const older = [&](int behind) {
                return std::format("session:{}", (2 * count) + behind);
            };
            // The older function still needs the older text.
            CHECK(releasedBy("let s = \"b\"").empty());
            CHECK(releasedBy("let f () = s") == Texts { older(1) + ".s", older(2) + ".f" });
        }
    }
    SECTION("through other functions, also some that call each other")
    {
        std::ignore = releasedBy("let s = 1; let f () = s; let g () = f () + 1; let s = 2; let f () = 3");
        CHECK(test.released.empty());
        CHECK(releasedBy("let g () = 0") == Texts { "session:1.s", "session:2.f", "session:3.g" });
        std::ignore = releasedBy("let t = true");
        std::ignore = releasedBy("let rec even (n: i64): bool = if n == 0 then t else odd (n - 1)\n"
                                 "and odd (n: i64): bool = if n == 0 then false else even (n - 1)\n");
        CHECK(releasedBy("let t = 1; let even = 1").empty());
        CHECK(releasedBy("let odd = 1") == Texts { "session:7.t", "session:8.even", "session:8.odd" });
    }
    SECTION("not what a value can still hold on to")
    {
        std::ignore = releasedBy("let s = 1; let mk (n: i64) = fun () -> s + n; let h = mk 3; let s = 2");
        CHECK(releasedBy("let mk = 1") == Texts { "session:2.mk" });
        std::ignore = releasedBy("let t = 1; let f () = t; let kept = [f]; let t = 2");
        CHECK(releasedBy("let f = 1").empty());
        std::ignore = releasedBy("let u = 1; let g () = u; let pick () = g; let k = pick (); let u = 2");
        CHECK(releasedBy("let g = 1; let pick = 1").size() == 1);
        std::ignore = releasedBy("let v = 1; let late () = seq { yield v }; let q = late (); let v = 2");
        CHECK(releasedBy("let late = 1").size() == 1);
    }
    SECTION("when a layer is closed, and not because of a definition that fails")
    {
        std::ignore = releasedBy("let s = 1; let f () = s; let s = 2");
        std::ignore = test.run("let f = 10 / 0", { Failed });
        CHECK(test.released.empty());
        CHECK(releasedBy("let f = 1") == Texts { "session:1.s", "session:2.f" });
    }
}

TEST_CASE("Prompt: a 'let rec' whose partner is in the next line", "[frontend][prompt][input]")
{
    auto test = TestFrontEnd {};
    std::string const even = "let rec even (n: i64): bool = if n == 0 then true else odd (n - 1)";
    std::string const odd = "and odd (n: i64): bool = if n == 0 then false else even (n - 1)";
    CHECK(test.frontEnd.look(even).status() == InputStatus::Open);
    CHECK(test.frontEnd.look("echo a; " + even).status() == InputStatus::Open);
    CHECK(test.frontEnd.readLine(even, "/").status() == InputStatus::Faulty);
    CHECK(test.frontEnd.goesOnWith(even, odd));
    CHECK_FALSE(test.frontEnd.goesOnWith(even, "echo a"));
    CHECK_FALSE(test.run(even + "\n" + odd + "\n").contains("line: "));
    CHECK(test.run("even 4") == "1-7");
    // These are mistakes, whatever follows.
    for (std::string const& line: { even + "\n",
                                    std::string { "let rec f (n: i64): i64 = nosuch + \"a\" + (1 + \"b\")" },
                                    std::string { "let f (n: i64): i64 = nosuch n" },
                                    std::string { "println nosuch; let rec f (n: i64): i64 = other n" } })
    {
        CAPTURE(line);
        CHECK(TestFrontEnd {}.frontEnd.look(line).status() == InputStatus::Faulty);
    }
}

TEST_CASE("Prompt: messages inside of a construct speak of the line", "[frontend][prompt][input]")
{
    auto test = TestFrontEnd {};
    for (auto const& [line, message]: {
             std::pair { "let f () = git status", "here, commands start with '&'" },
             std::pair { "let f () =\n  git status", "here, commands start with '&'" },
             std::pair { "if true then git status", "here, commands start with '&'" },
             std::pair { "println (git status)", "here, commands start with '&'" },
             std::pair { "if true then git --version", "here, commands start with '&'" },
             std::pair { "if true then (& a && b)", "'&&' between commands is not possible here" },
             std::pair { "if true then & a && b", "'&&' between commands is not possible here" },
             std::pair { "if true then & a || b", "'||' between commands is not possible here" },
         })
    {
        CAPTURE(line);
        CHECK(test.run(line) == std::format("line: {}", message));
    }
}

TEST_CASE("Prompt: a result in front of '&&' divides the line", "[frontend][prompt][input]")
{
    auto test = TestFrontEnd {};
    for (std::string const line: { "let f () = & true",
                                   "let g () = & false",
                                   "let ok = true",
                                   "let fs = [f]",
                                   "let mk (n: i64): result<i64, str> = Ok n" })
        REQUIRE_FALSE(test.run(line).contains("line: "));

    CHECK(test.run("f () && println \"done\"") == "1-5, 9-23");
    CHECK(test.run("f () && println \"done\"", { Failed }) == "1-5");
    CHECK(test.run("g () || println \"failed\"", { Failed }) == "1-5, 9-25");
    CHECK(test.run("g () || println \"failed\"") == "1-5");
    // From left to right, as in a shell.
    CHECK(test.run("f () && g () || println \"x\"", { {}, Failed }) == "1-5, 9-13, 17-28");
    CHECK(test.run("f () && g () || println \"x\"", { Failed }) == "1-5, 17-28");
    CHECK(test.run("f () || g () && ok", { Failed }) == "1-5, 9-13, 17-19");
    CHECK(test.run("f () && ok") == "1-5, 9-11");
    CHECK(test.run("f () && echo a") == "1-5, 9-15");
    CHECK(test.run("f () && let x = 1; x + 1").contains("line: "));
    CHECK(test.run("echo a; f () && println \"b\"; echo c") == "1-7, 9-13, 17-28, 30-36");
    CHECK(test.run("f ()\n&& println \"b\"") == "1-5, 4-15");
    // Also where no name tells the type, and for `unit`.
    CHECK(test.run("(fun () -> & true) () && println \"a\"") == "1-22, 26-37");
    CHECK(test.run("(mk 1) && println \"a\"") == "1-7, 11-22");
    CHECK(test.run("File.readAll \"a\" && println \"b\"") == "1-17, 21-32");
    CHECK(test.run("println \"a\" && println \"b\"") == "1-12, 16-27");
    CHECK(test.run("(\"a\" |> println) && println \"b\"") == "1-17, 21-32");
    CHECK(test.run("(\"a\" |> File.readAll) || println \"b\"", { Failed }) == "1-22, 26-37");
    // Behind a part that changes the names, the mistake shows only when the line gets there.
    CHECK(test.run("cd /; f () && println \"b\"") == "1-5, 7-11, 15-26");
    CHECK(test.run("cd /; f () && println nosuch || echo c") == "1-5, 7-11, unknown name 'nosuch'");
    CHECK(test.run("f () && println nosuch") == "line: unknown name 'nosuch'");
    CHECK(test.frontEnd.look("f () && println \"b\"").status() == InputStatus::Ready);
}

TEST_CASE("Prompt: what is one value stays one", "[frontend][prompt][input]")
{
    auto test = TestFrontEnd {};
    for (std::string const line:
         { "let a = 1", "let b = true", "let p = true", "let q = false", "let f () = & true" })
        REQUIRE_FALSE(test.run(line).contains("line: "));
    CHECK(test.run("a > 1 && b") == "1-11");
    CHECK(test.run("p && q || b") == "1-12");
    CHECK(test.run("f () == Ok () && b") == "1-19");
    CHECK(test.run("let c = p && q") == "1-15");
    CHECK(test.typeOf("c") == "bool");
    CHECK(test.run("if p && q then & echo a") == "1-24");
    CHECK(test.run("(p && q)") == "1-9");

    /// A line that is a mistake, and the hints for it.
    struct Mistake
    {
        std::string line;
        std::vector<std::string> hints;
    };

    for (auto const& [line, hints]: {
             Mistake { "b && println \"x\"", { "if b then println \"x\"" } },
             Mistake { "b || println \"x\"", { "if not (b) then println \"x\"" } },
             Mistake { "b && f ()", { "if b then (f ())?" } },
             Mistake { "b && f () && println \"x\"", { "if b then (f ())?", "" } },
             Mistake { "a && println \"x\"", { "", "" } },
             Mistake { "let d = f () && b", { "" } },
             Mistake { "(f () && b)", { "" } },
             Mistake { "(f () && b) && b", { "" } },
         })
    {
        CAPTURE(line);
        auto const input = test.frontEnd.readLine(line, "/");
        CHECK(input.status() == InputStatus::Faulty);
        auto found = std::vector<std::string> {};
        for (auto const& diagnostic: input.diagnostics())
            found.push_back(diagnostic.hint);
        CHECK(found == hints);
    }
    CHECK(test.run("if b then (f ())?") == "1-18");
}

TEST_CASE("Prompt: '&&' behind the function of a '|>'", "[frontend][prompt][input]")
{
    auto test = TestFrontEnd {};
    REQUIRE_FALSE(test.run("let ok = true").contains("line: "));
    for (auto const& [line, message, hint]: std::to_array<std::array<std::string, 3>>({
             { "\"a\" |> println && println \"b\"",
               "'&&' belongs to what stands behind the '|>' here: \"a\" would go to println && println \"b\"",
               "write (\"a\" |> println) && println \"b\"" },
             { "\"a\" |> println || println \"b\" && ok",
               "'||' belongs to what stands behind the '|>' here: \"a\" would go to println || println \"b\" "
               "&& ok",
               "write (\"a\" |> println) || println \"b\" && ok" },
         }))
    {
        CAPTURE(line);
        auto const input = test.frontEnd.readLine(line, "/");
        CHECK(input.status() == InputStatus::Faulty);
        REQUIRE(input.diagnostics().size() == 1);
        CHECK(input.diagnostics().front().message == message);
        CHECK(input.diagnostics().front().hint == hint);
    }
    CHECK(test.run("\"a\" |> println && println nosuch").contains("unknown name 'nosuch'"));
    CHECK(test.run("ok |> (fun x -> x) && ok").contains("belongs to"));
}

TEST_CASE("Prompt: a program in place of a definition with a mistake", "[frontend][prompt][input]")
{
    auto test = TestFrontEnd {};
    REQUIRE(test.run("let clean (s: str) = nosuch").contains("nosuch"));
    auto input = test.frontEnd.readLine("echo a | clean", "/");
    REQUIRE(input.status() == InputStatus::Ready);
    auto const part = input.next(PartEnd::Succeeded, "/");
    REQUIRE((part && *part));
    auto notices = std::vector<Diagnostic> { input.diagnostics().begin(), input.diagnostics().end() };
    notices.insert(notices.end(), (*part)->notices.begin(), (*part)->notices.end());
    REQUIRE(notices.size() == 1);
    CHECK(notices.front().severity == Severity::Warning);
    CHECK(notices.front().message
          == "'clean' is not defined, since its definition had a mistake; this runs the program 'clean'");
}

TEST_CASE("Prompt: the part around a place behind a function that gives a result",
          "[frontend][prompt][input]")
{
    auto test = TestFrontEnd {};
    std::ignore = test.run("let f () = & true");
    auto const part = test.frontEnd.examine("f () && println \"b\"", { .line = 1, .column = 12 }, "/");
    REQUIRE(part.has_value());
    CHECK(part->diagnostics.empty());
}
