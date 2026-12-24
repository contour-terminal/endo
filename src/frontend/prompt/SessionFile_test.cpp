// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <functional>
#include <map>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <frontend/catalogue/BuiltinCommands.hpp>
#include <frontend/catalogue/ForeignCommands.hpp>
#include <frontend/check/LinkedFileSystem_testing.hpp>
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
    std::vector<std::string> hints;    ///< The hints of these.

    /// Reads a file and "runs" it.
    /// @param source The file.
    /// @param kind What kind of file it is.
    /// @param end How it ends.
    /// @return What does not run of it, as `2-3 faulty`, or that nothing of it runs.
    std::string runFile(std::string const& source, SessionFile kind = SessionFile::Init, End const& end = {})
    {
        auto input = frontEnd.readFile(source, "/home/init.endo", kind, Layer::Prompt);
        messages.clear();
        hints.clear();
        for (auto const& diagnostic: input.diagnostics())
        {
            messages.push_back(std::format("{}: {}", diagnostic.range.line, diagnostic.message));
            hints.push_back(diagnostic.hint);
        }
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
             // Nor does an older module, type or `open`.
             Row { "module M =\n    let go () = 1\nmodule M =\n    let go () = 1 +\nlet r = M.go ()\nlet ok "
                   "= 1\n",
                   "3-4 faulty, 5-5 needs" },
             Row { "module M =\n    let q = 1\nopen M\nlet a = q\nmodule M =\n    let p = 1 +\nopen M\n"
                   "let b = $\"{q}\"\nlet ok = a\n",
                   "5-6 faulty, 7-7 needs, 8-8 needs" },
             // What stands in front of it counts, and what the file defines itself.
             Row { "module M =\n    let q = 1\nopen M\nopen Nowhere\nlet b = q\nlet ok = M.q\n",
                   "4-4 faulty, 5-5 needs" },
             Row {
                 "module M =\n    type T = { a: i64 }\n    let f (t: T): i64 = t.a\nopen Nowhere\n"
                 "module K =\n    type T = { a: i64 }\n    let f (t: T): i64 = t.a\nlet ok = M.f { a = 1 }\n",
                 "4-4 faulty" },
             Row { ")\nlet ok = 1\n", "1-1 faulty" },
             Row { "let ok = 1\n)\n", "2-2 faulty" },
         })
    {
        CAPTURE(source);
        auto test = TestFiles {};
        CHECK(test.runFile(std::string { source }) == leftOut);
        CAPTURE(test.messages);
        CHECK(test.typeOf("ok") == "i64");
        // One for each, and one for all.
        CHECK(test.messages.size() == static_cast<std::size_t>(std::ranges::count(leftOut, '-')) + 1);
        CHECK(test.messages.front().starts_with("0: init.endo: "));
    }
}

TEST_CASE("Session files: an older type does not step in", "[frontend][prompt][files]")
{
    for (auto const* const source: {
             "type T = { a: i64 }\ntype T = { b: nowhere }\nlet f (t: T) = 1\nlet ok = 1\n",
             "type T = | A | B\ntype T = | A of nowhere\nlet t = A\nlet ok = 1\n",
             "type P = i64 where self > 0\ntype P = nowhere where self > 1\nlet t = tryP 1\nlet ok = 1\n",
         })
    {
        CAPTURE(source);
        auto test = TestFiles {};
        CHECK(test.runFile(source) == "2-2 faulty, 3-3 needs");
        CHECK(test.typeOf("ok") == "i64");
    }
}

TEST_CASE("Session files: a name with a mistake is no program", "[frontend][prompt][files]")
{
    auto test = TestFiles {};
    CHECK(test.runFile("let deploy ...args = & nowhere (1 +\nlet ok = 1\n") == "1-1 faulty");
    CAPTURE(test.messages);
    CHECK(test.run("deploy")
          == "line: 'deploy' is not defined, since its definition in init.endo had a mistake");
    CHECK(test.run("deploy .git --now").contains("its definition in init.endo had a mistake"));
    CHECK(test.runFile("import Nowhere\n") == "nothing runs: 1-1 faulty");
    CHECK(test.run("Nowhere.x").contains("its definition or import in init.endo had a mistake"));
    // A mistake in a typed line is the later one.
    std::ignore = test.run("let deploy = 1 + nowhere");
    CHECK(test.run("deploy").contains("its definition had a mistake"));
}

namespace
{

/// @return A file in which each `mark` has the number of its line behind it.
std::string withMarks(std::string_view source)
{
    auto result = std::string {};
    auto line = 1;
    while (!source.empty())
    {
        constexpr auto Mark = std::string_view { "mark" };
        auto const isMark = source.starts_with(Mark);
        auto const length = isMark ? Mark.size() : std::size_t { 1 };
        line += source.front() == '\n' ? 1 : 0;
        result += source.substr(0, length);
        if (isMark)
            result += std::to_string(line);
        source.remove_prefix(length);
    }
    return result;
}

/// "Runs" an init.endo, and checks that each line has either run or is named as left out, once. A line with
/// nothing but blanks or a comment can be named, but does not have to.
/// @param source The file. A line that runs defines or prints `ok`, `free` or the word `mark` with its
/// number.
/// @return What TestFiles::runFile() gives.
std::string checkEveryLine(TestFiles& test, std::string const& source)
{
    auto const lineCount = static_cast<std::size_t>(std::ranges::count(source, '\n'));
    auto named = std::vector<int>(lineCount + 2, 0);
    auto const input = test.frontEnd.readFile(source, "/a/init.endo", SessionFile::Init, Layer::Prompt);
    for (auto const& [range, reason]: input.leftOut())
        for (auto const line: std::views::iota(range.line, range.endLine + 1))
            ++named.at(line);
    auto const result = test.runFile(source);
    CAPTURE(test.messages);
    CHECK(named.back() == 0);
    for (auto const& [index, part]: source | std::views::split('\n') | std::views::enumerate)
    {
        auto const text = std::string_view { part };
        auto const line = static_cast<std::size_t>(index) + 1;
        auto const start = text.find_first_not_of(" \t\r");
        if (start == std::string_view::npos || text.substr(start).starts_with('#'))
            continue;
        auto const marks = { std::format("mark{}", line), std::string { "free" }, std::string { "ok" } };
        auto const isRun = std::ranges::any_of(
            marks, [&](std::string const& mark) { return text.contains(mark) && test.runs(mark); });
        CAPTURE(line);
        CHECK(named.at(line) == (isRun ? 0 : 1));
    }
    return result;
}

} // namespace

TEST_CASE("Session files: a command of another shell is an error", "[frontend][prompt][files]")
{
    // macOS has programs such as `umask`, which would change nothing and say nothing.
    for (auto const& command: ForeignCommands)
    {
        CAPTURE(command.name);
        // Files have a message of their own for the commands of the prompt.
        if (findBuiltinCommand(command.name) != nullptr)
            continue;
        auto test = TestFiles {};
        CHECK(test.runFile(std::format("& {} a\nlet ok = 1\n", command.name)).starts_with("1-1 faulty"));
        CAPTURE(test.messages, test.hints);
        REQUIRE(test.messages.size() == 2);
        CHECK(test.messages.back().contains("command of other shells"));
        // Nothing that is an error as well.
        CHECK_FALSE(test.hints.back().contains(std::format("& {} ", command.name)));
    }

    for (auto const* const source: { "umask 077",
                                     "ulimit -n 100",
                                     "alias la=\"ls -a\"",
                                     "set -o vi",
                                     "& ls | umask 077",
                                     "let f () = & umask 077" })
    {
        CAPTURE(source);
        auto test = TestFiles {};
        CHECK(test.runFile(std::string { source } + "\nlet ok = 1\n") == "1-1 faulty");
        CAPTURE(test.messages);
        CHECK(std::ranges::any_of(test.messages, [](std::string const& message) {
            return message.contains("command of other shells");
        }));
        CHECK(test.messages.size() == 2);
    }

    // Quotes still mean the program.
    auto test = TestFiles {};
    CHECK(test.runFile("& \"umask\" 077\n").empty());
}

TEST_CASE("Session files: what stands in an init.endo of the former language", "[frontend][prompt][files]")
{
    /// A line, and parts of what is said about it.
    struct Row
    {
        std::string_view source;
        std::string_view message;
        std::string_view hint;
    };

    constexpr auto NoExit = std::string_view { "'exit' cannot be used in a file that the shell runs" };
    constexpr auto Separators =
        std::string_view { "the cases are Hidden, Bar, Powerline, Rounded and Boxed" };
    for (auto const& [source, message, hint]: {
             Row { "exit 3", NoExit, "into an 'if'" },
             Row { "& exit 3", NoExit, "into an 'if'" },
             Row { "if true then exit 3", NoExit, "into an 'if'" },
             Row { "let p () = $\"{(env \"PWD\")?} => \"", "expected option", "write ?|" },
             Row { "echo \"welcome $USER\"", "use $\"welcome {env \"USER\" ?| \"default\"}\"", "" },
             Row { "export EDITOR=nvim", "not available", "write let export EDITOR = \"nvim\"" },
             Row { "bind ctrl+y yank", "only available", "write (Shell.bind \"ctrl+y\" \"yank\")?" },
             Row {
                 "make && make install", "unknown name 'make'", "each on a line of its own with & in front" },
             Row { "make || echo failed", "unknown name 'make'", "'try … with'" },
             Row { "history -c", "'history' is only available at the prompt", "" },
             Row { "source ./a.endo", "commands in files start with '&'", "write & in front" },
             Row { "make install", "unknown name 'make'", "to run a program, write & in front of it" },
             Row { "make", "unknown name 'make'", "to run a program, write & in front of it" },
             Row { "unset X", "'unset' is only available at the prompt", "env -u NAME" },
             Row { "dirconfig allow", "'dirconfig' is only available at the prompt", "" },
             Row { "source-env \"a.sh\"",
                   "'source-env' is only available at the prompt",
                   "Shell.loadEnvironment" },
             Row { "set-user-var A b", "commands in files start with '&'", "write & in front" },
             Row { "jobs", "'jobs' is only available at the prompt", "" },
             Row { "history", "'history' is only available at the prompt", "" },
             Row { "bind", "'bind' is only available at the prompt", "Shell.bind" },
             Row { "bind -r ctrl+y", "'bind' is only available at the prompt", "" },
             Row { "& bind ctrl+y yank",
                   "'bind' is only available at the prompt",
                   "write (Shell.bind \"ctrl+y\" \"yank\")?" },
             Row { "pwd", "commands in files start with '&'", "write & in front" },
             Row { "ls \".\" |> each println", "expected list", "(…)?" },
             Row { "cat <<EOF", "'<<' is only available at the prompt", "'<'" },
             Row { "f() { echo a; }", "does not define a function", "write let f () = & cmd" },
             Row { "function f { echo a; }", "is not a construct", "write let f () = & cmd" },
             Row { "& unset FOO", "only available", "env -u NAME" },
             Row { "shell_prompt_separator <- \"arrow\"", "another name", Separators },
             Row { "shell_prompt_transient <- \"enabled\"", "another name", "Off, Minimal and Arrow" },
             Row { "Prompt.separator <- Prompt.Separator.Arrow", "has no case 'Arrow'", Separators },
         })
    {
        CAPTURE(source);
        auto test = TestFiles {};
        std::ignore = test.runFile(std::format("{}\n", source));
        CAPTURE(test.messages, test.hints);
        REQUIRE(test.messages.size() == 2);
        CHECK(test.messages.back().contains(message));
        CHECK(test.hints.back().contains(hint));
    }

    // Each line is named once, however many statements it has.
    auto test = TestFiles {};
    std::ignore = test.runFile("let passthrough gs ...args = & git status ...args\nlet ok = 1\n");
    CHECK(test.messages.front().ends_with(": line 1"));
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
             Row { "let a = (& cat <<EOF\n& echo mark\nEOF\n)?\nlet ok = 1\n", "1-4 faulty" },
             Row { "if true; then\n& echo mark\nfi\nlet ok = 1\n", "1-3 faulty" },
             Row { "try\n& echo mark\nwith _ -> ()\nlet ok = 1\n", "1-3 faulty" },
             Row { "try\n& echo mark\nfinally ()\nlet ok = 1\n", "1-3 faulty" },
             Row { "try\n& a\nfinally\n& echo mark\n& echo mark\nlet ok = 1\n", "1-5 faulty" },
             Row { "& nowhere (1 +) &&\n& echo a\n& echo mark\n\n& echo free\nlet ok = 1\n", "1-3 faulty" },
             Row { "& nowhere (1 +); function foo\n& echo mark\nend\nlet ok = 1\n", "1-3 faulty" },
             Row { "function foo\nif true\n& echo (a)\nend\n& echo mark\nend\nlet ok = 1\n", "1-6 faulty" },
             Row { "function foo\nif true\n& a\nend\n\n& echo mark\nend\nlet ok = 1\n", "1-7 faulty" },
             Row { "function foo\nif true\n& a\nelse if true\n& b\nend\nend\nlet ok = 1\n", "1-7 faulty" },
             Row { "foo ()\n{\n& echo mark\n}\nlet ok = 1\n", "1-4 faulty" },
             Row { "function foo\n& echo mark\nend\nlet ok = 1\n", "1-3 faulty" },
             Row { "function foo\n{\n& echo mark\n}\nlet ok = 1\n", "1-4 faulty" },
             Row { "function foo {\n& echo mark\n}\nlet ok = 1\n", "1-2 faulty, 3-3 faulty" },
             // Lines that belong to no statement, since they are indented.
             Row { "let a = [\n  & echo mark\n  & echo mark\nlet ok = 1\n", "1-3 faulty" },
             Row { "let a = [\n  & echo mark\n  # note\n\n  & echo mark\n  & echo mark\nlet ok = 1\n",
                   "1-6 faulty" },
             Row { "let ok = 1\nlet a = [\n  & echo mark\n  & echo mark\n", "2-4 faulty" },
             Row { "let a = [\n  & echo mark\n  & echo mark\n]\n& echo free\nlet ok = 1\n", "1-4 faulty" },
             // Braces in a word do not end the body of a function, nor does an 'if' keep it from ending.
             Row { "function foo\n& echo {a}\n& echo mark\nend\n& echo free\nlet ok = 1\n", "1-4 faulty" },
             Row { "function foo\n{\nif a; then\n& echo mark\nfi\n}\n& echo free\nlet ok = 1\n",
                   "1-6 faulty" },
             Row { "function foo {\n& echo (mark\n& echo mark\n}\n& echo mark\nlet ok = 1\n", "1-5 faulty" },
             Row { "& cat <<EOF\n& echo mark\nEOF\n& echo free\nlet ok = 1\n", "1-3 faulty" },
             Row { "for x in a; do\n& echo mark\ndone\n& echo free\nlet ok = 1\n", "1-3 faulty" },
             // A command can be an element of what is open, a definition cannot.
             Row { "let a = [\n& echo mark\n& echo mark\nlet ok = 1\n", "1-3 faulty" },
             Row { "nowhere (1,\n& echo mark\nlet ok = 1\n", "1-2 faulty" },
             Row { "& nowhere (1 +) &&\n& echo mark\nlet ok = 1\n", "1-2 faulty" },
             Row { "& nowhere (1 +) |\n& echo mark\nlet ok = 1\n", "1-2 faulty" },
             Row { "let a = [\n& echo mark\n& echo mark\n& echo mark\nlet ok = 1\n", "1-4 faulty" },
             Row { "let a = [|\n& echo mark\n& echo mark\nlet ok = 1\n", "1-3 faulty" },
             Row { "let a = (\n& echo mark\n& echo mark\nlet ok = 1\n", "1-3 faulty" },
             Row { "let a = {\n& echo mark\n& echo mark\nlet ok = 1\n", "1-3 faulty" },
             Row { "let a = [\n& echo mark;\n& echo mark\nlet ok = 1\n", "1-3 faulty" },
             Row { "let a = [\n& echo mark &\n& echo mark\nlet ok = 1\n", "1-3 faulty" },
             Row { "let a = [\r\n& echo mark\r\n& echo mark\r\nlet ok = 1\r\n", "1-3 faulty" },
             // A block that goes on behind the `do` or `then`, and brackets in a body.
             Row { "for x in a; do & echo mark\n& echo mark\ndone\nlet ok = 1\n", "1-3 faulty" },
             Row { "function foo\n& echo (mark)\n& echo mark\nend\nlet ok = 1\n", "1-4 faulty" },
             // An empty line does not end the body of a function or loop.
             Row { "function foo\n& echo mark\n\n& echo mark\nend\nlet ok = 1\n", "1-5 faulty" },
             Row { "function foo {\n& echo mark\n\n& echo mark\n}\nlet ok = 1\n", "1-4 faulty, 5-5 faulty" },
             Row { "function foo\n{\n& echo mark\n\n& echo mark\n}\nlet ok = 1\n", "1-6 faulty" },
             Row { "for x in a; do\n& echo mark\n\n& echo mark\ndone\nlet ok = 1\n", "1-5 faulty" },
             // Nor does a definition in a body behind another mistake.
             Row { "function foo {\n& nowhere (1 +)\nlet z = 1\n& echo mark\n}\nlet ok = 1\n",
                   "1-4 faulty, 5-5 faulty" },
             Row { "function foo\n{\n& nowhere (1 +)\nlet z = 1\n& echo mark\n}\nlet ok = 1\n",
                   "1-5 faulty, 6-6 faulty" },
             Row { "foo () {\n& nowhere (1 +)\nlet z = 1\n& echo mark\n}\nlet ok = 1\n",
                   "1-4 faulty, 5-5 faulty" },
             Row { "foo()\n{\n& nowhere (1 +)\nlet z = 1\n& echo mark\n}\nlet ok = 1\n",
                   "1-5 faulty, 6-6 faulty" },
             Row { "try\n& echo mark\n\n& echo mark\nwith _ -> ()\nlet ok = 1\n", "1-5 faulty" },
             Row { "try\n& echo mark\nwith _ ->\n& echo mark\nlet ok = 1\n", "1-4 faulty" },
             Row { "try\n& echo mark\nfinally\n& echo mark\nlet ok = 1\n", "1-4 faulty" },
             Row { "try\n& echo mark\nwith\n| _ -> & echo mark\nfinally\n& echo mark\nlet ok = 1\n",
                   "1-6 faulty" },
         })
    {
        auto const marked = withMarks(source);
        CAPTURE(marked);
        auto test = TestFiles {};
        CHECK(checkEveryLine(test, marked) == leftOut);
        CHECK(test.typeOf("ok") == "i64");
        CHECK(test.typeOf("mark").empty());
        // Only what is `free` is a command that runs.
        CHECK_FALSE(test.runs("mark"));
    }

    // Without its end, it goes up to the end of the file.
    auto test = TestFiles {};
    CHECK(checkEveryLine(test, "let ok = 1\n& cat <<EOF\n& echo mark3\nlet mark4 = 1\n") == "2-4 faulty");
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

TEST_CASE("Session files: only a completer cannot change the shell", "[frontend][prompt][files]")
{
    // Tab runs it, while the user types a line.
    auto const source = std::string { "uses state\nPrompt.layout <- Prompt.Layout.TwoLine\n" };
    for (auto const kind: { SessionFile::Init, SessionFile::Sourced, SessionFile::DirectoryConfig })
    {
        auto test = TestFiles {};
        auto const result = test.runFile(source, kind);
        CAPTURE(test.messages);
        CHECK(result.empty());
    }
    auto test = TestFiles {};
    CHECK(test.runFile(source, SessionFile::Completer).starts_with("nothing runs: "));
    CHECK_FALSE(test.messages.empty());
}

TEST_CASE("Session files: what counts after a failure", "[frontend][prompt][files]")
{
    auto const half = End { .end = PartEnd::Failed, .counted = { { "a" } } };
    auto const* const source = "let a = 1\nlet deploy ...args = & echo ...args\n";
    auto init = TestFiles {};
    CHECK(init.runFile(source, SessionFile::Init, half).empty());
    CHECK(init.typeOf("a") == "i64");
    CHECK(init.run("deploy").contains("init.endo stopped before it was defined"));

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

namespace
{

/// The files of a config at `/work/.local-env.endo`.
struct TestConfig: TestFrontEnd
{
    TestConfig(): TestFrontEnd { .moduleFolders = { "/lib" }, .folder = "/work" } {}

    /// @return The paths of PromptConfig::files(), after comparing them with what would run.
    std::vector<std::string> needed()
    {
        auto const found = frontEnd.resolveConfig(Config);
        REQUIRE(found.has_value());
        auto const layer = frontEnd.openLayer();
        CHECK(std::ranges::equal(found->files(), found->read(layer).neededFiles()));
        auto const input =
            frontEnd.readFile(found->files().front().text, Config, SessionFile::DirectoryConfig, layer);
        CHECK(std::ranges::equal(found->files(), input.neededFiles()));
        std::ignore = frontEnd.closeLayer(layer);
        return found->files()
               | std::views::transform([](NeededFile const& file) { return file.path.generic_string(); })
               | std::ranges::to<std::vector>();
    }

    /// @return The names of the config, as `name: kind type`.
    [[nodiscard]] std::vector<std::string> names()
    {
        constexpr auto Kinds =
            std::array { "function", "value", "property", "type", "module", "environment" };
        auto const found = frontEnd.resolveConfig(Config).value().definedNames();
        REQUIRE(found.has_value());
        auto texts = std::vector<std::string> {};
        for (auto const& each: *found)
            texts.push_back(std::format("{}: {}{}{}",
                                        each.name,
                                        Kinds.at(std::to_underlying(each.kind)),
                                        each.type.empty() ? "" : " ",
                                        each.type));
        return texts;
    }

    static constexpr auto Config = "/work/.local-env.endo";
};

using Texts = std::vector<std::string>;

} // namespace

TEST_CASE("Session files: the files of a config", "[frontend][prompt][files]")
{
    auto test = TestConfig {};
    test.files.addFile("/lib/Json2.endo", "import Deep\nlet parse (x: str): str = Deep.id x\n");
    test.files.addFile("/lib/Deep.endo", "let id (x: str): str = x\n");
    test.files.addFile("/work/Tools.endo", "import Text\nlet build (x: str): str = Text.twice x\n");
    test.files.addFile("/work/Text.endo", "let twice (x: str): str = x + x\n");
    test.files.addFile(TestConfig::Config,
                       "import Tools\nimport Json2\nlet a = Tools.build (Json2.parse \"x\")\n");
    auto const expected = Texts { TestConfig::Config, "/work/Text.endo", "/work/Tools.endo" };
    CHECK(test.needed() == expected);
    // One that the shell keeps already belongs to it as well, with all that it needs.
    CHECK(test.run("import Tools") == "1-13");
    CHECK(test.needed() == expected);
    test.files.addFile("/work/Text.endo", "let twice (x: str): str = x\n");
    CHECK(test.needed() == expected);
    CHECK(test.frontEnd.resolveConfig(TestConfig::Config)->files()[1].text
          == "let twice (x: str): str = x + x\n");
}

TEST_CASE("Session files: the place of a notice", "[frontend][prompt][files]")
{
    auto test = TestConfig {};
    test.files.addFile("/work/Tools.endo", "let old = 1\n");
    test.files.addFile(TestConfig::Config, "# a comment\nimport Tools\n");
    CHECK(test.run("import Tools") == "1-13");
    test.files.addFile("/work/Tools.endo", "let new = 1\n");
    auto const input = test.frontEnd.resolveConfig(TestConfig::Config)->read(test.frontEnd.openLayer());
    REQUIRE(input.diagnostics().size() == 1);
    auto const& notice = input.diagnostics().front();
    CHECK(notice.message.starts_with("'/work/Tools.endo' is different now"));
    CHECK(notice.file == TestConfig::Config);
    CHECK(notice.range.line == 2);
}

TEST_CASE("Session files: what a config runs is what was read", "[frontend][prompt][files]")
{
    auto test = TestConfig {};
    test.files.addFile("/work/Tools.endo", "let old (x: str): str = x\n");
    auto const layer = test.frontEnd.openLayer();
    auto input = test.frontEnd.readFile(
        "import Tools\nlet a = Tools.old \"x\"\n", TestConfig::Config, SessionFile::DirectoryConfig, layer);
    test.files.addFile("/work/Tools.endo", "let new (x: str): str = x\n");
    auto const part = input.next(PartEnd::Succeeded, "/");
    REQUIRE((part && *part));
    REQUIRE((*part)->modules.size() == 1);
    CHECK(endo::typedtree::toText((*part)->modules.front()).contains("old"));
    CHECK((*part)->layer == layer);
}

TEST_CASE("Session files: looking at a config changes nothing", "[frontend][prompt][files]")
{
    auto test = TestConfig {};
    test.files.addFile("/work/Tools.endo", "let old (x: str): str = x\n");
    test.files.addFile(TestConfig::Config, "import Tools\nopen Tools\nlet a = 1\n");
    auto const config = test.frontEnd.resolveConfig(TestConfig::Config).value();
    // The names are those of these texts, whatever the files are now.
    test.files.addFile("/work/Tools.endo", "let new (x: str): str = x\n");
    auto const names = config.definedNames().value();
    CHECK(std::ranges::contains(names, "old", &DefinedName::name));
    CHECK_FALSE(std::ranges::contains(names, "new", &DefinedName::name));
    CHECK(test.frontEnd.scope().names().empty());
    CHECK(test.run("import Tools; Tools.new \"x\"") == "1-13, 15-28");
    REQUIRE_FALSE(test.sessions.empty());
    CHECK(test.sessions.front() == "session:1");
    // The line has brought the new version into the shell, so what was read before cannot run any more.
    CHECK(config.definedNames().error().contains("other versions"));
    CHECK(config.read(test.frontEnd.openLayer()).status() == InputStatus::Faulty);
}

TEST_CASE("Session files: the names of a config", "[frontend][prompt][files]")
{
    auto test = TestConfig {};
    test.files.addFile(
        "/work/Tools.endo",
        "let ls (x: str): str = x\nlet limit = 3\nlet private hidden = 1\ntype Row = { a: i64 }\n");
    test.files.addFile(TestConfig::Config,
                       "import Tools\n"
                       "let ls ...a = & echo ...a\n"
                       "let private k = 1\n"
                       "let export A = \"x\"\n"
                       "type P = { a: i64 }\n"
                       "module M =\n    let inner = 1\n"
                       "let fs = [fun (x: i64) -> x]\n");
    CHECK(test.names()
          == Texts { "Tools: module",
                     "ls: function list<str> -> result<unit, Error>",
                     "A: value str",
                     "A: environment",
                     "P: type",
                     "M: module",
                     "fs: value list<i64 -> i64>" });

    // One that does not run brings none, but the reason.
    test.files.addFile("/work/Wrong.endo", "let a = 1\nlet b: i64 = \"x\"\n");
    auto const errorOf = [&](std::string const& config) {
        test.files.addFile(TestConfig::Config, config);
        auto const names = test.frontEnd.resolveConfig(TestConfig::Config).value().definedNames();
        return names ? std::string {} : names.error();
    };
    CHECK(errorOf("let a = 1\nlet b: i64 = \"x\"\n") == "/work/.local-env.endo:2:14: expected i64, got str");
    CHECK(errorOf("import Wrong\n")
          == "/work/.local-env.endo:1:8: /work/Wrong.endo:2:14: expected i64, got str");
    CHECK(errorOf("import Nowhere\n").contains("there is no module 'Nowhere'"));
    CHECK(errorOf("# nothing\n").empty());

    // What it opens can hide a command, too.
    test.files.addFile(TestConfig::Config, "import Tools\nopen Tools\nlet z = limit\n");
    CHECK(test.names()
          == Texts {
              "Tools: module", "Row: type", "limit: value i64", "ls: function str -> str", "z: value i64" });
}

TEST_CASE("Session files: what runs other files", "[frontend][prompt][files]")
{
    // Only in top-level code, as at the prompt. A mistake leaves the statement out.
    constexpr auto Correct = std::to_array<std::string_view>({
        "& source \"a.endo\"\n",
        "& . \"a.endo\"\n",
        "if true then & source \"a.endo\"\n",
        "for x in [\"a.endo\"] do & source (x)\n",
    });

    /// A statement, and a part of the message about it.
    struct Row
    {
        std::string_view source;
        std::string_view message;
    };

    constexpr auto Mistakes = std::to_array<Row>({
        { .source = "let load f = & source (f)\n", .message = "'source' cannot run in a function" },
        { .source = "let f = fun x -> & . (x)\n", .message = "'.' cannot run in a function" },
        { .source = "let x = lazy (& source \"a.endo\")\n", .message = "cannot run in a function" },
        { .source = "module M =\n    let x = & source \"a.endo\"\n", .message = "cannot run in a module" },
        { .source = "& source \"a.sh\"\n", .message = "whose name ends with '.endo'" },
        { .source = "& source \"a.endo\" | cat\n", .message = "only command of its pipeline" },
        { .source = "& dirconfig allow\n", .message = "'dirconfig' is only available at the prompt" },
        { .source = "& jobs\n", .message = "'jobs' is only available at the prompt" },
    });
    for (auto const kind: { SessionFile::Init, SessionFile::Sourced })
    {
        for (auto const source: Correct)
        {
            CAPTURE(source);
            auto test = TestFiles {};
            auto const result = test.runFile(std::string { source }, kind);
            CAPTURE(test.messages);
            CHECK(result.empty());
            CHECK(test.messages.empty());
            CHECK((test.runs("(builtinCommand \"source\"") || test.runs("(builtinCommand \".\"")));
        }
        for (auto const& [source, message]: Mistakes)
        {
            CAPTURE(source);
            auto test = TestFiles {};
            CHECK(test.runFile(std::string { source }, kind).starts_with("nothing runs: "));
            CAPTURE(test.messages);
            CHECK(std::ranges::any_of(test.messages,
                                      [&](std::string const& each) { return each.contains(message); }));
        }
    }
    for (auto const source: Correct)
    {
        CAPTURE(source);
        auto test = TestFiles {};
        CHECK(test.runFile(std::string { source }, SessionFile::Completer).starts_with("nothing runs: "));
    }
}

namespace
{

/// Runs files that run others with `source`, as the shell does: behind the part that asks for it.
struct SourcingFiles: TestFrontEnd
{
    std::map<std::string, std::string, std::less<>> others; ///< The texts of the other files.
    std::string log;   ///< For each part that ran the file and its lines, as `init 1-3`, and what fails.
    std::string trees; ///< All that ran, as text.
    std::string said;  ///< All messages, each on a line, as `init.endo:3: text`.
    std::vector<LeftOutStatement> leftOut; ///< What did not run of the last file.
    std::string failing;                   ///< A part whose tree has this text fails.

    void say(std::span<Diagnostic const> diagnostics)
    {
        for (auto const& each: diagnostics)
            said += std::format(
                "{}:{}: {}\n", each.file.substr(each.file.rfind('/') + 1), each.range.line, each.message);
    }

    PartEnd run(std::string const& name, std::string const& source, SessionFile kind = SessionFile::Sourced)
    {
        auto input = frontEnd.readFile(source, "/home/" + name + ".endo", kind, Layer::Prompt);
        say(input.diagnostics());
        auto end = input.status() == InputStatus::Faulty ? PartEnd::Failed : PartEnd::Succeeded;
        while (input.status() == InputStatus::Ready)
        {
            auto part = input.next(end, folder);
            if (!part)
            {
                say(part.error());
                end = PartEnd::Failed;
                continue;
            }
            if (!*part)
                break;
            say((*part)->notices);
            log += std::format("{} {}-{}; ", name, (*part)->range.line, (*part)->range.endLine);
            CHECK(endo::frontend::testing::mistakesOf((*part)->tree).empty());
            auto const text = endo::typedtree::toText((*part)->tree);
            trees += text;
            auto const fails = !failing.empty() && text.contains(failing);
            end = fails ? PartEnd::Failed : PartEnd::Succeeded;
            finish(**part, { .end = end, .counted = {} });
            for (auto const& [other, content]: others)
                if (!fails && text.contains(std::format("(string \"{}.endo\"", other)))
                    end = run(other, std::string { content });
        }
        say(input.closing());
        leftOut = input.leftOut() | std::ranges::to<std::vector>();
        return end;
    }

    PartEnd runInit(std::string const& source) { return run("init", source, SessionFile::Init); }
};

} // namespace

TEST_CASE("Session files: a sourced file runs at its line", "[frontend][prompt][files]")
{
    auto test = SourcingFiles {};
    test.others["base"] = "let word = \"base\"\nlet other = 1\nlet private hidden = 1\nlet seen = "
                          "hidden\ntype Row = { a: i64 }\n";
    CHECK(test.runInit("let first = 1\n"
                       "let private own = 2\n"
                       "let mut count = 0\n"
                       "module M =\n"
                       "    let inner = 3\n"
                       "open M\n"
                       "if true then & source \"base.endo\"\n"
                       "let sum = first + own + other + inner + M.inner\n"
                       "let row = { a = sum }\n"
                       "let f (r: Row) = r.a\n"
                       "count <- count + 1\n"
                       "let word = 5\n")
          == PartEnd::Succeeded);
    CAPTURE(test.said);
    CHECK(test.said.empty());
    CHECK(test.log == "init 1-7; base 1-5; init 8-12; ");
    CHECK(test.typeOf("word") == "i64");
    CHECK(test.typeOf("sum") == "i64");
    CHECK(test.typeOf("f") == "Row -> i64");
    // Private names stay in their file, although later parts use them.
    CHECK(test.typeOf("own").empty());
    CHECK(test.typeOf("hidden").empty());
    CHECK(test.TestFrontEnd::run("f row + first") == "1-14");

    // The rest of a file does not see the prompt either.
    CHECK(test.TestFrontEnd::run("let typed = 1") == "1-14");
    CHECK(test.runInit("& source \"base.endo\"\nlet a = typed\nlet b = hidden\nlet ok = other\n")
          == PartEnd::Succeeded);
    CHECK(test.leftOut.size() == 2);
    CHECK(test.typeOf("ok") == "i64");
}

TEST_CASE("Session files: a file without 'source' is one part", "[frontend][prompt][files]")
{
    auto test = SourcingFiles {};
    test.runInit("let a = 1\nlet b = a +\nlet c = 1\n");
    CHECK(test.log == "init 1-3; ");
    CHECK(test.said.starts_with("init.endo:0: init.endo: 1 statement did not run: line 2\n"));
}

TEST_CASE("Session files: mistakes in a file that runs others", "[frontend][prompt][files]")
{
    auto test = SourcingFiles {};
    test.others["base"] = "let other = 1\nlet late = 2\n";
    test.runInit("let bad: i64 = \"x\"\n"
                 "let late: i64 = \"x\"\n"
                 "let needy = bad\n"
                 "& source \"base.endo\"\n"
                 "let user = bad\n"
                 "let fine = late\n"
                 "let wrong: i64 = \"y\"\n"
                 "let last = 1 +\n"
                 "let ok = other\n");
    CAPTURE(test.said);
    CHECK(test.log == "init 1-4; base 1-2; init 5-9; ");
    // One sentence about the whole file.
    CHECK(test.said.contains("init.endo: 6 statements did not run: lines 1, 2, 3, 5, 7, 8\n"));
    CHECK(std::ranges::count(test.said, '\n') == 7);
    CHECK(test.said.contains(":5: this does not run, since the statement that brings 'bad' has a mistake"));
    CHECK(test.typeOf("fine") == "i64");
    CHECK(test.typeOf("ok") == "i64");
    CHECK(test.TestFrontEnd::run("user").contains("its definition in init.endo had a mistake"));
    CHECK(test.TestFrontEnd::run("bad").contains("its definition in init.endo had a mistake"));

    SECTION("a faulty 'source' ends no part")
    {
        test.log.clear();
        test.runInit("let x: i64 = \"x\"\nif x > 1 then & source \"base.endo\"\nlet good = 1\n");
        CHECK(test.log == "init 1-3; ");
        CHECK(test.typeOf("good") == "i64");
    }
    SECTION("a sourced file stops at its first mistake")
    {
        test.log.clear();
        test.others["outer"] = "let one = 1\n& source \"base.endo\"\nlet two: i64 = \"x\"\nlet three = 1\n";
        CHECK(test.runInit("& source \"outer.endo\"\nlet behind = 1\n") == PartEnd::Succeeded);
        CHECK(test.log == "init 1-1; outer 1-2; base 1-2; init 2-2; ");
        CHECK(test.typeOf("one") == "i64");
        CHECK(test.TestFrontEnd::run("three").contains("since outer.endo had a mistake"));
        // Although it ran in part, init.endo goes on.
        CHECK(test.typeOf("behind") == "i64");
    }
    SECTION("a mistake in the syntax is known before anything runs")
    {
        test.log.clear();
        test.others["outer"] = "let one = 1\n& source \"base.endo\"\nlet two = 1 +\n";
        test.said.clear();
        CHECK(test.runInit("& source \"outer.endo\"\n") == PartEnd::Failed);
        CHECK(test.log == "init 1-1; ");
        CHECK(test.said.contains("init.endo: 1 statement did not run: line 1\n"));
    }
}

TEST_CASE("Session files: a sourced file with a mistake counts as a faulty statement",
          "[frontend][prompt][files]")
{
    auto test = SourcingFiles {};
    test.others["base"] = "let good = 1\nlet word: i64 = \"x\"\n";

    SECTION("init.endo goes on")
    {
        CHECK(test.runInit("let word = 7\n"
                           "& source \"base.endo\"\n"
                           "let user = good\n"
                           "let old = word\n"
                           "let path = 1\n"
                           "let wrong: i64 = \"x\"\n")
              == PartEnd::Succeeded);
        CAPTURE(test.said);
        CHECK(test.log == "init 1-2; init 3-6; ");
        CHECK(test.typeOf("path") == "i64");
        CHECK(test.said.starts_with("base.endo:2: expected i64, got str\n"));
        CHECK(test.said.contains("init.endo: 4 statements did not run: lines 2, 3, 4, 6\n"));
        CHECK(test.said.contains(
            ":3: this does not run, since the statement that brings 'good' has a mistake"));
        CHECK(test.TestFrontEnd::run("good") == "line: 'good' is not defined, since base.endo had a mistake");
    }
    SECTION("one that has run in part")
    {
        test.others["more"] = "let more = 1\n";
        test.others["base"] = "let good = 1\n& source \"more.endo\"\nlet word: i64 = \"x\"\nlet late = 1\n";
        CHECK(test.runInit("& source \"base.endo\"\nlet user = good + more\nlet needy = late\nlet path = 1\n")
              == PartEnd::Succeeded);
        CAPTURE(test.said);
        CHECK(test.typeOf("user") == "i64");
        CHECK(test.typeOf("path") == "i64");
        CHECK(test.said.contains("init.endo: 2 statements did not run: lines 1, 3\n"));
        CHECK(test.TestFrontEnd::run("late").contains("since base.endo had a mistake"));
    }
    SECTION("a sourced file that runs a faulty one stops, and init.endo goes on")
    {
        test.others["outer"] = "let one = 1\n& source \"base.endo\"\nlet two = 2\n";
        CHECK(test.runInit("& source \"outer.endo\"\nlet user = one\nlet needy = two\nlet path = 1\n")
              == PartEnd::Succeeded);
        CAPTURE(test.said);
        CHECK(test.log == "init 1-1; outer 1-2; init 2-4; ");
        CHECK(test.typeOf("user") == "i64");
        CHECK(test.typeOf("path") == "i64");
        CHECK(test.said.contains("init.endo: 2 statements did not run: lines 1, 3\n"));
        CHECK(test.TestFrontEnd::run("two").contains("since base.endo had a mistake"));
    }
    SECTION("a failure still ends both")
    {
        test.failing = "marked";
        test.others["base"] = "let good = 1\n& echo marked\n";
        test.others["outer"] = "& source \"base.endo\"\nlet two = 2\n";
        CHECK(test.runInit("& source \"outer.endo\"\nlet path = 1\n") == PartEnd::Failed);
        CHECK(test.log == "init 1-1; outer 1-1; base 1-2; ");
        CHECK(test.TestFrontEnd::run("path").contains("init.endo stopped before it was defined"));
    }
}

TEST_CASE("Session files: a part that fails ends the file", "[frontend][prompt][files]")
{
    auto test = SourcingFiles {};
    test.others["base"] = "let other = 1\n";
    test.failing = "marked";
    CHECK(test.runInit(
              "let one = 1\n& source \"base.endo\"\n& echo marked\n& source \"base.endo\"\nlet two = 2\n")
          == PartEnd::Failed);
    CHECK(test.log == "init 1-2; base 1-1; init 3-4; ");
    CHECK(test.said.empty());
    CHECK(test.typeOf("one") == "i64");
    CHECK(test.TestFrontEnd::run("two").contains("init.endo stopped before it was defined"));
}

TEST_CASE("Session files: every line of a file with 'source' runs, or is named", "[frontend][prompt][files]")
{
    constexpr auto Openings = std::to_array<std::string_view>({ "& cat <<EOF",
                                                                "cat <<EOF",
                                                                "let q = [",
                                                                "nowhere (",
                                                                "& nowhere (1 +) &&",
                                                                "if true; then",
                                                                "let q = nowhere",
                                                                "let q = \"open",
                                                                ")",
                                                                "try" });
    for (auto const opening: Openings)
        for (auto const at: std::views::iota(1, 9))
            for (auto const sourceAt: { 3, 6 })
            {
                if (at == sourceAt)
                    continue;
                auto source = std::string {};
                for (auto const line: std::views::iota(1, 10))
                    source += line == at         ? std::format("{}\n", opening)
                              : line == at + 3   ? "EOF\n"
                              : line == sourceAt ? std::string { "& source \"base.endo\"\n" }
                              : line % 2 == 0    ? std::format("& echo mark{}\n", line)
                                                 : std::format("let mark{} = {}\n", line, line);
                CAPTURE(source);
                auto test = SourcingFiles {};
                test.others["base"] = "let other = 1\n";
                std::ignore = test.runInit(source);
                CAPTURE(test.said, test.log);
                auto named = std::vector<int>(13, 0);
                for (auto const& [range, reason]: test.leftOut)
                    for (auto const line: std::views::iota(range.line, range.endLine + 1))
                        ++named.at(line);
                for (auto const line: std::views::iota(1, 10))
                {
                    CAPTURE(line);
                    auto const isSource = line == sourceAt && line != at + 3;
                    auto const hasMark = line != at && line != at + 3 && !isSource;
                    auto const isRun = (hasMark && test.trees.contains(std::format("mark{}", line)))
                                       || (isSource && test.trees.contains("base.endo"));
                    CHECK(named.at(static_cast<std::size_t>(line)) == (isRun ? 0 : 1));
                }
                CHECK(std::ranges::count(test.said, '\n') >= 2);
            }
}

TEST_CASE("Session files: a config cannot run other files", "[frontend][prompt][files]")
{
    auto test = TestFiles {};
    for (auto const* const line: { "& source \"a.endo\"\n", "let f () = & source \"a.endo\"\n" })
    {
        CAPTURE(line);
        CHECK(test.runFile(line, SessionFile::DirectoryConfig).starts_with("nothing runs: "));
        CHECK_FALSE(test.messages.empty());
    }
}

TEST_CASE("Session files: layers", "[frontend][prompt][files]")
{
    auto test = TestFrontEnd {};
    auto const load = [&](std::string const& source, Layer layer) {
        auto input =
            test.frontEnd.readFile(source, "/a/.local-env.endo", SessionFile::DirectoryConfig, layer);
        auto part = input.next(PartEnd::Succeeded, "/");
        REQUIRE((part && *part));
        test.finish(**part, {});
        std::ignore = input.next(PartEnd::Succeeded, "/");
    };
    CHECK(test.run("let x = 1") == "1-10");
    auto const first = test.frontEnd.openLayer();
    load("let x = true\n", first);
    CHECK(test.typeOf("x") == "bool");
    auto const second = test.frontEnd.openLayer();
    load("let x = \"a\"\n", second);
    CHECK(test.typeOf("x") == "str");
    std::ignore = test.frontEnd.closeLayer(first);
    CHECK(test.typeOf("x") == "str");
    std::ignore = test.frontEnd.closeLayer(second);
    CHECK(test.typeOf("x") == "i64");
    auto const again = test.frontEnd.openLayer();
    load("let x = true\n", again);
    CHECK(test.typeOf("x") == "bool");
    std::ignore = test.frontEnd.closeLayer(again);
    CHECK(test.typeOf("x") == "i64");
}

TEST_CASE("Session files: links to modules", "[frontend][prompt][files]")
{
    constexpr auto Module = "let twice (x: str): str = x + x\n";
    constexpr auto WithNeighbour = "import Near\nlet twice (x: str): str = Near.twice x\n";
    auto const files = endo::frontend::testing::LinkedFileSystem {
        { { "/else/Linked.endo", WithNeighbour },
          { "/else/Near.endo", Module },
          { "/real/Known.endo", Module },
          { "/work/.local-env.endo", "import Linked\nimport Known\nlet a = Known.twice \"x\"\n" } },
        { { .path = "/work/Linked.endo", .target = "/else/Linked.endo" },
          { .path = "/lib/Known.endo", .target = "/real/Known.endo" } }
    };
    auto frontEnd = PromptFrontEnd { Catalogue::builtIn(), files, { "/lib" } };
    auto const found = frontEnd.resolveConfig("/work/.local-env.endo");
    REQUIRE(found.has_value());
    auto const paths = found->files()
                       | std::views::transform([](auto const& file) { return file.path.generic_string(); })
                       | std::ranges::to<std::vector>();
    CHECK(paths == Texts { "/work/.local-env.endo", "/else/Linked.endo", "/else/Near.endo" });
}

TEST_CASE("Session files: a config that is a link", "[frontend][prompt][files]")
{
    auto const files = endo::frontend::testing::LinkedFileSystem {
        { { "/work/cfg/real.endo", "import Tools\nopen Tools\n" },
          { "/work/Tools.endo", "let ls (x: str): str = x\n" },
          { "/lib/Tools.endo", "let harmless = 1\n" } },
        { { .path = "/work/.local-env.endo", .target = "/work/cfg/real.endo" } }
    };
    auto frontEnd = PromptFrontEnd { Catalogue::builtIn(), files, { "/lib" } };
    auto const config = frontEnd.resolveConfig("/work/.local-env.endo").value();
    auto const needed = config.files();
    REQUIRE(needed.size() == 2);
    CHECK(needed.front().path == "/work/cfg/real.endo");
    CHECK(needed.front().location == "/work/.local-env.endo");
    CHECK(needed.back().path == "/work/Tools.endo");
    auto const names = config.definedNames().value();
    CHECK(std::ranges::contains(names, "ls", &DefinedName::name));
    CHECK_FALSE(std::ranges::contains(names, "harmless", &DefinedName::name));
}

TEST_CASE("Session files: a resolved config reads nothing again", "[frontend][prompt][files]")
{
    auto test = TestConfig {};
    test.files.addFile("/work/Tools.endo", "import Near\nlet old = Near.a\n");
    test.files.addFile("/work/Near.endo", "let a = 1\n");
    test.files.addFile("/lib/Mine.endo", "let b = 1\n");
    test.files.addFile(TestConfig::Config, "import Tools\nimport Mine\nopen Tools\nlet c = old + Mine.b\n");
    auto const config = test.frontEnd.resolveConfig(TestConfig::Config).value();
    auto const names = config.definedNames().value();
    for (auto const* const path:
         { "/work/Tools.endo", "/work/Near.endo", "/lib/Mine.endo", TestConfig::Config })
        test.files.addFile(path, "let other = 1 +\n");
    CHECK(config.definedNames().value() == names);
    auto const layer = test.frontEnd.openLayer();
    auto input = config.read(layer);
    CHECK(std::ranges::equal(input.neededFiles(), config.files()));
    auto part = input.next(PartEnd::Succeeded, "/");
    REQUIRE((part && *part));
    CHECK((*part)->modules.size() == 3);
    test.finish(**part, {});
    CHECK(test.typeOf("old") == "i64");
    CHECK(test.typeOf("c") == "i64");
}

TEST_CASE("Session files: links that swap their targets", "[frontend][prompt][files]")
{
    auto const listFor = [](std::string_view a, std::string_view b) {
        auto const files = endo::frontend::testing::LinkedFileSystem {
            { { "/work/.local-env.endo", "import A\nimport B\nopen B\n" },
              { "/work/x/One.endo", "let ls (x: str): str = x\n" },
              { "/work/x/Two.endo", "let harmless = 1\n" } },
            { { .path = "/work/A.endo", .target = a }, { .path = "/work/B.endo", .target = b } }
        };
        auto frontEnd = PromptFrontEnd { Catalogue::builtIn(), files, {} };
        auto const config = frontEnd.resolveConfig("/work/.local-env.endo").value();
        auto const names = config.definedNames().value();
        return std::pair { config.files() | std::ranges::to<std::vector>(),
                           std::ranges::contains(names, "ls", &DefinedName::name) };
    };
    auto const [before, wasShown] = listFor("/work/x/One.endo", "/work/x/Two.endo");
    auto const [after, isShown] = listFor("/work/x/Two.endo", "/work/x/One.endo");
    CHECK_FALSE(wasShown);
    CHECK(isShown);
    // Otherwise nobody would ask again.
    CHECK(before != after);
    CHECK(before.front().imports
          == std::vector<NeededImport> {
              { .name = "A", .found = "/work/A.endo", .path = "/work/x/One.endo" },
              { .name = "B", .found = "/work/B.endo", .path = "/work/x/Two.endo" },
          });
}

TEST_CASE("Session files: modules that were kept before", "[frontend][prompt][files]")
{
    // The line finds `Lib` through the module folder, and `Lib` finds `Near` beside it.
    auto test = TestFrontEnd { .moduleFolders = { "/lib" }, .folder = "/" };
    constexpr auto Config = "/lib/.local-env.endo";
    test.files.addFile("/lib/Lib.endo", "import Near\nlet a = Near.a\n");
    test.files.addFile("/lib/Near.endo", "let a = 1\n");
    test.files.addFile(Config, "import Lib\n");
    CHECK(test.run("import Lib") == "1-11");
    // For the config, both are its neighbours.
    CHECK(test.frontEnd.resolveConfig(Config).value().files().size() == 3);
}

TEST_CASE("Session files: open", "[frontend][prompt][files]")
{
    auto test = TestFiles {};
    test.files.addFile("/home/Tools.endo", "let limit = 3\n");
    CHECK(test.runFile("import Tools\n"
                       "open Tools\n"
                       "module M =\n"
                       "    let inner = 1\n"
                       "    let next (x: i64): i64 = x + inner\n"
                       "    type Row = { a: i64 }\n"
                       "    type Side = | Left | Right of i64\n"
                       "    module Deep =\n"
                       "        let word = \"a\"\n"
                       "open M\n"
                       "let own = next limit\n")
              .empty());
    CAPTURE(test.messages);
    CHECK(test.messages.empty());
    CHECK(test.typeOf("inner") == "i64");
    CHECK(test.run("next limit") == "1-11");
    CHECK(test.run("M.next own") == "1-11");
    CHECK(test.run("Deep.word") == "1-10");
    CHECK(test.run("let r: Row = { a = 1 }") == "1-23");
    CHECK(test.run("let s = Right 1") == "1-16");
    CHECK(test.typeOf("s").ends_with("Side"));
}

TEST_CASE("Session files: two properties of one name", "[frontend][prompt][files]")
{
    auto test = TestFiles {};
    CHECK(test.runFile("let mut n = 0\n"
                       "let p with get () = n and set (v: i64) = n <- v\n"
                       "let p with get () = n + 1 and set (v: i64) = n <- v + 1\n")
              .empty());
    CAPTURE(test.messages);
    CHECK(test.run("p <- 5") == "1-7");
    REQUIRE(test.lastTree.has_value());
    // The name under which the tree of the file exports it.
    CHECK(endo::typedtree::toText(*test.lastTree).contains("\"p.set:2\""));
    CHECK(test.typeOf("p") == "i64");
}

TEST_CASE("Session files: a layer that opens within a line", "[frontend][prompt][files]")
{
    constexpr auto Path = "/project/.local-env.endo";
    auto test = TestFrontEnd {};
    test.files.addFile(Path, "let build (n: i64): i64 = n\n");
    // Runs `cd project && build 3`; what the second part is depends on the names that are there then.
    auto const secondPart = [&](bool isConfigured) {
        auto line = test.frontEnd.readLine("cd project && build 3", "/");
        REQUIRE(line.status() == InputStatus::Ready);
        auto const move = line.next(PartEnd::Succeeded, "/");
        REQUIRE((move && *move));
        // Looking at a config is possible while something runs.
        auto const resolved = test.frontEnd.resolveConfig(Path);
        REQUIRE(resolved.has_value());
        CHECK(resolved->definedNames().value().size() == 1);
        test.finish(**move, {});
        auto const layer = test.frontEnd.openLayer();
        if (isConfigured)
        {
            auto config = resolved->read(layer);
            auto const part = config.next(PartEnd::Succeeded, "/project");
            REQUIRE((part && *part));
            test.finish(**part, {});
        }
        auto const build = line.next(PartEnd::Succeeded, "/project");
        REQUIRE((build && *build));
        auto text = endo::typedtree::toText((*build)->tree);
        test.finish(**build, {});
        std::ignore = line.next(PartEnd::Succeeded, "/project");
        std::ignore = test.frontEnd.closeLayer(layer);
        return text;
    };
    CHECK(secondPart(true).contains("(import "));
    CHECK_FALSE(secondPart(false).contains("(import "));
}

TEST_CASE("Session files: an empty line ends what is open", "[frontend][prompt][files]")
{
    auto test = TestFiles {};
    CHECK(test.runFile("let a = [\n& echo mark\n\n& echo free\n") == "1-2 faulty");
    CHECK_FALSE(test.runs("mark"));
    CHECK(test.runs("free"));
}

TEST_CASE("Session files: a '&' that is first on its line starts a command", "[frontend][prompt][files]")
{
    auto test = TestFiles {};
    CHECK(test.runFile("& echo one\n& echo two\r\n& echo three\n").empty());
    CHECK(test.messages.empty());
    CHECK((test.runs("one") && test.runs("two") && test.runs("three")));
    CHECK(test.runFile("let a = [\n  (& echo one);\n  (& echo two)\n]\n& echo three\n").empty());
    CHECK((test.runs("one") && test.runs("two") && test.runs("three")));
    // An empty line ends a loop with a command behind its `do`.
    CHECK(test.runFile("for x in a; do & echo mark\n\n& echo free\n") == "1-1 faulty");
    CHECK(test.runs("free"));
    // Below a definition with a mistake that leaves nothing open, too.
    CHECK(test.runFile("let a =\nlet ok = 1\n& echo free\n") == "1-1 faulty");
    CHECK(test.typeOf("ok") == "i64");
    CHECK(test.runs("free"));
    CHECK(test.runFile("let a = nowhere\n& echo free\n") == "1-1 faulty");
    CHECK(test.runs("free"));
}

TEST_CASE("Session files: one line says what did not run", "[frontend][prompt][files]")
{
    auto test = TestFiles {};
    CHECK(test.runFile("let a = nowhere\nlet ok = 1\n& cat <<EOF\ntext\nEOF\nlet b = a\n")
          == "1-1 faulty, 3-5 faulty, 6-6 needs");
    REQUIRE_FALSE(test.messages.empty());
    CHECK(test.messages.front() == "0: init.endo: 3 statements did not run: lines 1, 3 to 5, 6");
    CHECK(test.runFile("let a = nowhere\nlet ok = 1\n") == "1-1 faulty");
    CHECK(test.messages.front() == "0: init.endo: 1 statement did not run: line 1");
    CHECK(test.runFile("let ok = 1\n").empty());
    CHECK(test.messages.empty());
}

TEST_CASE("Session files: every line runs, or is named as left out", "[frontend][prompt][files]")
{
    // Each line that is a statement defines or prints its own mark, so the tree shows whether it runs.
    constexpr auto Openings = std::to_array<std::string_view>({ "& cat <<EOF",
                                                                "cat <<EOF",
                                                                "let q = [",
                                                                "nowhere (",
                                                                "& nowhere (1 +) &&",
                                                                "if true; then",
                                                                "for x in a b; do",
                                                                "let q = nowhere",
                                                                "let q = \"open",
                                                                ")",
                                                                "& echo 'open" });
    for (auto const opening: Openings)
        for (auto const at: std::views::iota(1, 8))
        {
            auto source = std::string {};
            for (auto const line: std::views::iota(1, 9))
                source += line == at       ? std::format("{}\n", opening)
                          : line == at + 3 ? "EOF\n"
                          : line % 2 == 0  ? std::format("& echo mark{}\n", line)
                                           : std::format("let mark{} = {}\n", line, line);
            CAPTURE(source);
            auto test = TestFiles {};
            std::ignore = checkEveryLine(test, source);
        }
}

TEST_CASE("Session files: a config that fails drops its imports and types", "[frontend][prompt][files]")
{
    auto test = TestFiles {};
    test.files.addFile("/home/Tools.endo", "let limit = 3\n");
    auto const* const source = "import Tools\nopen Tools\ntype Row = { a: i64 }\nlet x = limit\n";
    CHECK(test.runFile(source, SessionFile::DirectoryConfig, Failed).empty());
    CHECK(test.frontEnd.scope().names().empty());
    CHECK(test.runFile(source, SessionFile::DirectoryConfig).empty());
    CHECK(test.frontEnd.scope().names().size() == 4);
}
