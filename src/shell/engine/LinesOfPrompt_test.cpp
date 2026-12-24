// SPDX-License-Identifier: Apache-2.0
// Lines as they are typed, read by the front end and run by the engine, part by part.
#include <shell/engine/PromptLines.hpp>
#include <shell/engine/TestSurroundings.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <array>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/prompt/Prompt.hpp>
#include <frontend/syntax/TestHereDocuments.hpp>

using Catch::Matchers::ContainsSubstring;
using namespace endo;
using namespace endo::engine;
using namespace endo::engine::testing;

namespace
{

/// Keeps what is shown as one text.
class ShownMessages final: public PromptMessages
{
  public:
    void show(frontend::Diagnostic const& diagnostic, std::string_view /*source*/) override
    {
        all += std::format("{} [{}]\n", diagnostic.message, diagnostic.hint);
    }

    void show(std::string_view text) override { all += std::format("{}\n", text); }

    std::string all;
};

/// A prompt with the real front end and engine.
struct Prompt
{
    TestSurroundings around;
    core::platform::NativeFileSystem files;
    frontend::PromptFrontEnd frontEnd { frontend::Catalogue::builtIn(), files, {} };
    std::unique_ptr<PromptTrees> trees = treesOf(frontEnd);
    Engine engine = Engine::create(around.get()).value();
    ShownMessages messages;
    PromptLines lines { engine, *trees, around.system.directory, messages, around.requests };
    PromptLines::Result last; ///< How the last line ended.

    /// Not an aggregate: `Prompt {}` could not initialize `files`, whose constructor is explicit.
    Prompt() = default;

    /// Runs a line.
    /// @return What it printed, and then what was reported.
    std::string operator()(std::string const& line)
    {
        last = lines.runLine(line);
        return around.output.take() + around.errors.take() + std::exchange(messages.all, {});
    }
};

/// A part in front of another one, and whether that runs.
struct Start
{
    std::string_view text;
    bool isFollowed;
    int exitCode;
};

/// All ways in which one part follows another.
constexpr auto Starts = std::to_array<Start>({
    { .text = "", .isFollowed = true, .exitCode = 0 },
    { .text = "true; ", .isFollowed = true, .exitCode = 0 },
    { .text = "false; ", .isFollowed = true, .exitCode = 1 },
    { .text = "false\n", .isFollowed = true, .exitCode = 1 },
    { .text = "true && ", .isFollowed = true, .exitCode = 0 },
    { .text = "false && ", .isFollowed = false, .exitCode = 1 },
    { .text = "true || ", .isFollowed = false, .exitCode = 0 },
    { .text = "false || ", .isFollowed = true, .exitCode = 1 },
    { .text = "false && true || ", .isFollowed = true, .exitCode = 1 },
    { .text = "true || false && ", .isFollowed = true, .exitCode = 0 },
    { .text = "endo-test-program exit 5; ", .isFollowed = true, .exitCode = 5 },
    { .text = "endo-test-program exit 5 && ", .isFollowed = false, .exitCode = 5 },
});

} // namespace

TEST_CASE("LinesOfPrompt.where_a_file_stops")
{
    /// A file, and what is known when it has ended.
    struct Row
    {
        std::string_view source;
        std::string_view stop;
        std::string_view skipped;
    };

    constexpr auto Endless = std::string_view {
        "let rec deep (n: i64) : i64 = 1 + deep (n + 1)\nlet a = 1\nlet r = deep 1\nlet b = 2\n"
    };
    for (auto const& [source, stop, skipped]: {
             Row { .source = "let a = 1\nprintln a\n", .stop = "", .skipped = "" },
             Row { .source = "let a = 1\n& endo-test-program exit 3\n\nlet b = 2\nprintln b\n",
                   .stop = "f stopped at line 2: 'endo-test-program' failed with exit code 3",
                   .skipped = "lines 4 to 5 did not run" },
             Row { .source = "let a = 1\n& endo-test-program exit 3\nprintln a\n",
                   .stop = "f stopped at line 2: 'endo-test-program' failed with exit code 3",
                   .skipped = "line 3 did not run" },
             Row { .source = "let a = 1\n& nosuch\n", .stop = "f stopped at line 2", .skipped = "" },
             Row { .source = "let a = 1\nlet f n = 10 / n\nlet b = 2\nlet c = f 0\nlet d = 3\n",
                   .stop = "f stopped at line 4",
                   .skipped = "line 5 did not run" },
             Row { .source = "let a = 0\nif a == 0 then\n    println (1 / a)\n",
                   .stop = "f stopped at line 2",
                   .skipped = "" },
             // A function counts only if all values in front of it do.
             Row { .source = "& endo-test-program exit 3\nlet f n = 1\n",
                   .stop = "f stopped at line 1: 'endo-test-program' failed with exit code 3",
                   .skipped = "" },
             Row { .source = "& endo-test-program exit 3\nlet a = 1\nlet f n =\n    let b = n\n    b\n",
                   .stop = "f stopped at line 1: 'endo-test-program' failed with exit code 3",
                   .skipped = "lines 2 to 5 did not run" },
             // Nobody knows which of them it was.
             Row { .source = "let f n = 10 / n\nprintln (f 0)\nprintln (f 1)\nlet a = 1\nprintln a\n",
                   .stop = "f stopped between lines 2 and 4",
                   .skipped = "line 5 did not run" },
             Row { .source = Endless, .stop = "f stopped at line 3", .skipped = "line 4 did not run" },
         })
    {
        CAPTURE(source);
        auto prompt = Prompt {};
        auto const result = prompt.lines.runFile(
            std::string { source }, "/home/init.endo", frontend::SessionFile::Init, frontend::Layer::Prompt);
        CAPTURE(prompt.messages.all);
        REQUIRE(result.status == frontend::InputStatus::Ready);
        REQUIRE(result.stop.has_value() == !stop.empty());
        if (!result.stop)
            continue;
        CHECK(describeStop("f", *result.stop) == stop);
        CHECK((result.stop->skipped ? describeSkipped(*result.stop->skipped) : "") == skipped);
    }
}

TEST_CASE("LinesOfPrompt.where_a_file_with_source_stops")
{
    /// A file that runs others, and what is known when it has ended.
    struct Row
    {
        std::string_view source;
        std::string_view stop;
        std::string_view skipped;
    };

    auto prompt = Prompt {};
    auto const& folder = prompt.around.directory;
    REQUIRE(prompt.around.system.directory.changeDirectory(folder.path()));
    for (auto const& [name, text]: {
             std::pair { "good.endo", "let good = 1\n" },
             std::pair { "work.endo", "let a = 1\n& endo-test-program exit 3\nlet b = 2\n" },
             std::pair { "outer.endo", "let c = 1\n\n& source \"work.endo\"\nlet d = 2\n" },
             std::pair { "wrong.endo", "let e: i64 = \"x\"\n" },
             std::pair { "circle.endo", "& source \"circle.endo\"\n" },
         })
        std::ofstream { folder / name, std::ios::binary } << text;

    for (auto const& [source, stop, skipped]: {
             Row { .source = "& source \"good.endo\"\nlet x = good\n", .stop = "", .skipped = "" },
             // In the part in front of the `source`, all of the rest is missing.
             Row { .source = "let x = 1\n& endo-test-program exit 3\n& source \"good.endo\"\n\nlet y = "
                             "2\nlet z = 3\n# "
                             "end\n",
                   .stop = "f stopped at line 2: 'endo-test-program' failed with exit code 3",
                   .skipped = "lines 3 to 6 did not run" },
             // In a later part, with the lines of the whole file.
             Row {
                 .source =
                     "let x = 1\n& source \"good.endo\"\nlet y = 2\n& endo-test-program exit 3\nlet z = 3\n",
                 .stop = "f stopped at line 4: 'endo-test-program' failed with exit code 3",
                 .skipped = "line 5 did not run" },
             Row { .source = "& source \"good.endo\"\n& endo-test-program exit 3\n& source "
                             "\"good.endo\"\nlet y = 2\n",
                   .stop = "f stopped at line 2: 'endo-test-program' failed with exit code 3",
                   .skipped = "lines 3 to 4 did not run" },
             // In a sourced file, and in one that this one runs.
             Row {
                 .source = "let x = 1\nif true then\n    & source \"work.endo\"\nlet y = 2\nlet z = 3\n",
                 .stop =
                     "f stopped at line 2: work.endo stopped at line 2: 'endo-test-program' failed with exit "
                     "code 3",
                 .skipped = "lines 4 to 5 did not run" },
             Row { .source = "& source \"outer.endo\"\nlet y = 2\n",
                   .stop = "f stopped at line 1: outer.endo stopped at line 3: work.endo stopped at line 2: "
                           "'endo-test-program' failed with exit code 3",
                   .skipped = "line 2 did not run" },
             Row {
                 .source = "& source \"work.endo\"\n",
                 .stop =
                     "f stopped at line 1: work.endo stopped at line 2: 'endo-test-program' failed with exit "
                     "code 3",
                 .skipped = "" },
             Row { .source = "& source \"circle.endo\"\nlet y = 2\n",
                   .stop = "f stopped at line 1: circle.endo stopped at line 1",
                   .skipped = "line 2 did not run" },
             // A mistake stops nothing.
             Row { .source = "& source \"wrong.endo\"\nlet y = 2\n", .stop = "", .skipped = "" },
             Row { .source = "let y = 2\n& source \"wrong.endo\"\n", .stop = "", .skipped = "" },
         })
    {
        CAPTURE(source);
        auto const result = prompt.lines.runFile(
            std::string { source }, "/home/init.endo", frontend::SessionFile::Init, frontend::Layer::Prompt);
        CAPTURE(prompt.messages.all);
        REQUIRE(result.status == frontend::InputStatus::Ready);
        CHECK((result.stop ? describeStop("f", *result.stop) : "") == stop);
        CHECK((result.stop && result.stop->skipped ? describeSkipped(*result.stop->skipped) : "") == skipped);
        CHECK((result.end == frontend::PartEnd::Succeeded) == stop.empty());
    }
}

TEST_CASE("LinesOfPrompt.export")
{
    auto prompt = Prompt {};
    for (auto const& start: Starts)
    {
        CAPTURE(start.text);
        CHECK(prompt("export A=old").empty());
        auto const line = std::format("{}export A=new B=x", start.text);
        CHECK(prompt(std::format("{}; echo $A", line)) == (start.isFollowed ? "new\n" : "old\n"));
    }
    // What follows it runs only if it ran.
    CHECK(prompt("export A=1 && echo $A || echo no") == "1\n");
    CHECK(prompt("false && export A=2 || echo $A") == "1\n");

    CHECK(prompt("export A='a  b' B=\"$A c\"; echo $A $B").contains("another value"));
    CHECK(prompt("echo $A") == "1\n");
    CHECK(prompt("export A='a  b'; export B=\"$A c\"; echo $A, $B") == "a  b, a  b c\n");
    CHECK(prompt("export HOME=/h; export A=~/x:~/y:z~; echo $A") == "/h/x:/h/y:z~\n");
    CHECK(prompt("export A=; echo \"[$A]\"") == "[]\n");

    // A `\\` in the value, and lines that it joins.
    CHECK(prompt(R"(export A=a\ b B=\$x\;; echo "$A" "$B")") == "a b $x;\n");
    CHECK(prompt("export A=1 \\\n  B=2; echo $A$B") == "12\n");
    CHECK(prompt("export A=/x\\\n/y; echo $A") == "/x/y\n");
    CHECK(prompt(R"(export A=C:\Users; echo "$A")") == "C:\\Users\n");
    CHECK(prompt(R"(export A=C:\My\ Files)").contains("single quotes"));

    // The text of a here-document in front of it is no command, and none behind it is lost.
    if (!endo::frontend::testing::hasNoHereDocuments())
        CHECK(prompt("cat <<EOF; export A=new; echo $A\nexport A=text\nEOF\necho $A")
              == "export A=text\nnew\nnew\n");
    if (!endo::frontend::testing::hasNoHereDocuments())
        CHECK(prompt("export A=1 && cat <<EOF\n[$A]\nEOF") == "[1]\n");
}

TEST_CASE("LinesOfPrompt.export_computes_all_values_first")
{
    auto prompt = Prompt {};
    CHECK(prompt(R"(export A=1 B=$(echo (env "A" ?| "none")); echo $A $B)") == "1 none\n");
    CHECK(prompt(R"(export A=2 B=$(echo (env "A" ?| "none")) C=3; echo $A $B $C)") == "2 1 3\n");
    // If one of them fails, none is set.
    std::ignore = prompt("export A=new B=$(endo-test-program exit 3) C=new");
    CHECK(prompt.last.exitCode == 3);
    CHECK(prompt("echo $A $B $C") == "2 1 3\n");
    std::ignore = prompt("export A=$(endo-test-program exit 3) B=new");
    CHECK(prompt("echo $A $B $C") == "2 1 3\n");
    // Names of the user stay what they are.
    CHECK(prompt("let value1 = \"mine\"").empty());
    CHECK(prompt("export A=x B=$(echo (value1)); echo $B; println value1") == "mine\nmine\n");
}

TEST_CASE("LinesOfPrompt.a_variable_where_one_word_is_needed")
{
    auto prompt = Prompt {};
    auto const folder = prompt.around.directory / "with two  blanks";
    std::filesystem::create_directory(folder);
    auto const start = prompt.around.system.directory.currentDirectory();
    CHECK(prompt(std::format("export DIR='{}' EMPTY=", folder.generic_string())).empty());
    CHECK(prompt("let show (a: str) ...args = println $\"<{a}> {length args}\"").empty());

    CHECK(prompt("cd $DIR && echo there") == "there\n");
    CHECK(prompt.around.system.directory.currentDirectory().filename() == folder.filename());
    CHECK(prompt("cd / && cd ${DIR}").empty());
    CHECK(prompt.around.system.directory.currentDirectory().filename() == folder.filename());
    CHECK(prompt("show $DIR $DIR") == std::format("<{}> 1\n", folder.generic_string()));
    CHECK(prompt("ls $DIR |> length") == prompt("ls \"$DIR\" |> length"));

    // Without a value nothing starts, and what is behind `&&` does not run.
    for (auto const* const name: { "EMPTY", "NOT_SET" })
    {
        CAPTURE(name);
        auto const message = std::format("needs one word here, but ${} is empty or not set\n", name);
        CHECK(prompt(std::format("cd ${} && echo there", name)) == "'cd' " + message);
        CHECK(prompt.last.exitCode == 1);
        CHECK(prompt.around.system.directory.currentDirectory().filename() == folder.filename());
        CHECK(prompt(std::format("show ${} b && echo there", name)) == "'show' " + message);
        CHECK(prompt(std::format("ls ${} |> length", name)) == "'ls' " + message);
        CHECK(prompt(std::format("cd ${} || echo no", name)).starts_with("no\n"));
        // For a program it is no word at all, as before; so is one behind the fixed arguments.
        CHECK(prompt(std::format("endo-test-program a ${} b", name)) == "[a][b]\n");
        CHECK(prompt(std::format("show a ${}", name)) == "<a> 0\n");
    }
    REQUIRE(prompt.around.system.directory.changeDirectory(start));
}

TEST_CASE("LinesOfPrompt.functions_behind_a_pipe")
{
    auto prompt = Prompt {};
    // There is no such program, but a function of the library.
    CHECK(prompt("echo a | toUpper") == "'toUpper' was not found, but it is a function: write | (toUpper)\n");
    CHECK(prompt.last.exitCode == 127);
    // One that takes what it runs stands behind no pipe.
    CHECK(prompt("time endo-test-program")
          == "'time' was not found, but there is a function of this name: write (time (fun () -> …))\n");
    CHECK(prompt("echo a | nosuch") == "'nosuch' was not found\n");
    CHECK(prompt("echo a | (toUpper)") == "A\n");
    // A program of this name runs, with a warning only for a function of the user.
    CHECK(prompt("echo a | endo-test-program") == "\n");
    CHECK(prompt("let wc (s: str) = s").empty());
    CHECK_THAT(prompt("echo a | wc -l"), ContainsSubstring("'wc' is a function, but this runs the program"));
    CHECK(prompt("(\"a\" |> println) && println \"b\"") == "a\nb\n");
    CHECK(prompt("(\"nosuch\" |> File.readAll) && println \"b\"").contains("b\n") == false);
}

TEST_CASE("LinesOfPrompt.nothing_runs_that_is_not_meant")
{
    auto prompt = Prompt {};
    CHECK(prompt("let log a b = println $\"{a}{b}\"").empty());
    CHECK(prompt("export V=1").empty());
    for (auto const* const line: { "echo a; log \"x\" & echo b",
                                   "echo a; endo-test-program http://x/?a=1&echo b",
                                   "echo a; echo $(cd / && echo b)",
                                   "echo a; echo $(unset V)" })
    {
        CAPTURE(line);
        auto const text = prompt(line);
        CHECK_FALSE(text.starts_with("a\n"));
        CHECK(prompt.last.exitCode == 1);
        CHECK(prompt.around.jobs.list().empty());
    }
    CHECK(prompt("echo $V") == "1\n");
}

TEST_CASE("LinesOfPrompt.unset")
{
    auto prompt = Prompt {};
    for (auto const& start: Starts)
    {
        CAPTURE(start.text);
        CHECK(prompt("export A=a").empty());
        CHECK(prompt(std::format("{}unset A; echo \"[$A]\"", start.text))
              == (start.isFollowed ? "[]\n" : "[a]\n"));
    }
    CHECK(prompt("unset NOT_THERE").empty());
    CHECK(prompt.last.exitCode == 0);
    CHECK_THAT(prompt("unset \"A=B\" || echo failed"), ContainsSubstring("cannot unset 'A=B'"));
}

TEST_CASE("LinesOfPrompt.exit")
{
    auto prompt = Prompt {};
    for (auto const& start: Starts)
    {
        CAPTURE(start.text);
        std::ignore = prompt("true");
        CHECK(prompt(std::format("{}exit 7; echo after", start.text)) == (start.isFollowed ? "" : "after\n"));
        CHECK(prompt.last.shellExit == (start.isFollowed ? std::optional { 7 } : std::nullopt));

        // Without a code it is that of what ran before.
        std::ignore = prompt("true");
        CHECK(prompt(std::format("{}exit", start.text)).empty());
        CHECK(prompt.last.shellExit == (start.isFollowed ? std::optional { start.exitCode } : std::nullopt));
    }
    CHECK(prompt("exit (3 + 4)").empty());
    CHECK(prompt.last.shellExit == 7);
    std::ignore = prompt("endo-test-program exit 9");
    CHECK(prompt("exit").empty());
    CHECK(prompt.last.shellExit == 9);
    CHECK_THAT(prompt("echo a; exit x"), ContainsSubstring("x"));
    CHECK_FALSE(prompt.last.shellExit);
}

TEST_CASE("LinesOfPrompt.variables_of_a_command")
{
    auto prompt = Prompt {};
    for (auto const& start: Starts)
    {
        CAPTURE(start.text);
        CHECK(prompt("export A=old").empty());
        CHECK(prompt(std::format("{}A=new endo-test-program variable A; echo .", start.text))
              == (start.isFollowed ? "new.\n" : ".\n"));
        CHECK(prompt("echo $A") == "old\n");
    }
    // The arguments see the value from before, and only the first command has the new one.
    CHECK(prompt("A=1 endo-test-program $A") == "[old]\n");
    CHECK(prompt("A=1 B=2 endo-test-program variable B && echo $A") == "2old\n");
    CHECK(prompt("A=1 endo-test-program variable A | cat") == "1");
    CHECK(prompt("A=a\\ b endo-test-program variable A") == "a b");
    if (!endo::frontend::testing::hasNoHereDocuments())
        CHECK(prompt("A=1 endo-test-program copy <<EOF; echo b\nx$A\nEOF") == "xold\nb\n");

    // Nothing of a line with a mistake runs.
    for (auto const* const line:
         { "echo a; A=1", "echo a; A=1 echo b", "echo a; A=1 endo-test-program | sh" })
    {
        CAPTURE(line);
        CHECK_FALSE(prompt(line).starts_with("a\n"));
        CHECK(prompt.last.exitCode == 1);
    }
    CHECK_THAT(prompt("A=1"), ContainsSubstring("export A=1"));
}

TEST_CASE("LinesOfPrompt.background")
{
    auto prompt = Prompt {};
    for (auto const& start: Starts)
    {
        CAPTURE(start.text);
        auto const line = std::format("{}endo-test-program b &", start.text);
        if (start.text.ends_with("&& ") || start.text.ends_with("|| "))
        {
            CHECK_THAT(prompt(line), ContainsSubstring("several commands"));
            CHECK(prompt.around.jobs.list().empty());
            continue;
        }
        CHECK(prompt(std::format("{} wait", line)) == "[b]\n");
        CHECK(prompt.last.exitCode == 0);
        std::ignore = prompt.around.jobs.takeNews();
    }

    // The programs end only once a file is there that is made after `&`, so no machine is too slow for this.
    // If `&` waited, the program would give up after 20 s; REQUIRE, so that this happens only once.
    auto const fileNamed = [&](char const* name) {
        return std::format("\"{}\"", (prompt.around.directory / name).generic_string());
    };
    if (!endo::frontend::testing::hasNoHereDocuments())
        CHECK(prompt("endo-test-program copy <<EOF & wait; echo b\na\nEOF\necho c") == "a\nb\nc\n");
    REQUIRE(prompt(std::format("endo-test-program until {0} 20 & \\\n echo first; echo go > {0}; wait",
                               fileNamed("continued")))
            == "first\ndone\n");

    // It does not wait, so what follows is there first.
    REQUIRE(prompt(std::format("endo-test-program until {0} 20 & echo first; echo go > {0}; wait",
                               fileNamed("first")))
            == "first\ndone\n");
    CHECK(prompt("A=1 endo-test-program variable A & wait; echo \"[$A]\"") == "1[]\n");
    REQUIRE(prompt(std::format("false; endo-test-program until {0} 20 & echo $?; echo go > {0}; wait",
                               fileNamed("status")))
            == "0\ndone\n");
    std::ignore = prompt.around.jobs.takeNews();

    auto const foreground = fileNamed("foreground");
    std::ignore = prompt(std::format("endo-test-program until {} 20 &", foreground));
    REQUIRE_THAT(prompt("jobs"), ContainsSubstring("Running"));
    CHECK_THAT(prompt(std::format("echo go > {}; fg", foreground)), ContainsSubstring("done"));
    CHECK(prompt("jobs").empty());
}

TEST_CASE("LinesOfPrompt.jobs_that_do_not_exist")
{
    auto prompt = Prompt {};
    for (auto const* const line: { "fg", "bg", "fg 999", "bg 999", "wait 999" })
    {
        CAPTURE(line);
        CHECK_THAT(prompt(line), ContainsSubstring("there is no job"));
        CHECK(prompt.last.exitCode != 0);
        CHECK_THAT(prompt(std::format("{} || echo no", line)), ContainsSubstring("no\n"));
        CHECK(prompt(std::format("false && {}; echo a", line)) == "a\n");
    }
}
