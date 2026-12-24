// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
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

TEST_CASE("Session files: a name with a mistake is no program", "[frontend][prompt][files]")
{
    auto test = TestFiles {};
    CHECK(test.runFile("let deploy ...args = & nowhere (1 +\nlet ok = 1\n") == "1-1 faulty");
    CAPTURE(test.messages);
    CHECK(test.run("deploy").contains("its definition had a mistake"));
    CHECK(test.run("deploy .git --now").contains("its definition had a mistake"));
}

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
             // A command can be an element of what is open, a definition cannot.
             Row { "let a = [\n& echo mark\n& echo mark\nlet ok = 1\n", "1-3 faulty" },
             Row { "nowhere (1,\n& echo mark\nlet ok = 1\n", "1-2 faulty" },
             Row { "& nowhere (1 +) &&\n& echo mark\nlet ok = 1\n", "1-2 faulty" },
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

    /// @return The paths of configFiles(), after comparing them with what would run.
    std::vector<std::string> needed()
    {
        auto const found = frontEnd.configFiles(Config);
        REQUIRE(found.has_value());
        auto const layer = frontEnd.openLayer();
        auto const input =
            frontEnd.readFile(found->front().text, Config, SessionFile::DirectoryConfig, layer);
        CHECK(std::ranges::equal(*found, input.neededFiles(), [](auto const& left, auto const& right) {
            return left.path == right.path && left.text == right.text;
        }));
        std::ignore = frontEnd.closeLayer(layer);
        return *found
               | std::views::transform([](NeededFile const& file) { return file.path.generic_string(); })
               | std::ranges::to<std::vector>();
    }

    /// @return The names of the config, as `name: kind type`.
    [[nodiscard]] std::vector<std::string> names() const
    {
        constexpr auto Kinds =
            std::array { "function", "value", "property", "type", "module", "environment" };
        auto const found = frontEnd.definedNames(frontEnd.configFiles(Config).value());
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
    CHECK(test.frontEnd.configFiles(TestConfig::Config)->at(1).text == "let twice (x: str): str = x + x\n");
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
    auto const files = test.frontEnd.configFiles(TestConfig::Config).value();
    // The names are those of these texts, whatever the files are now.
    test.files.addFile("/work/Tools.endo", "let new (x: str): str = x\n");
    auto const names = test.frontEnd.definedNames(files).value();
    CHECK(std::ranges::contains(names, "old", &DefinedName::name));
    CHECK_FALSE(std::ranges::contains(names, "new", &DefinedName::name));
    CHECK(test.frontEnd.scope().names().empty());
    CHECK(test.run("import Tools; Tools.new \"x\"") == "1-13, 15-28");
    REQUIRE_FALSE(test.sessions.empty());
    CHECK(test.sessions.front() == "session:1");
    // Without its text, a module is missing, and nothing that needs it adds a name.
    auto const alone = test.frontEnd.definedNames(std::span { files }.first(1)).value();
    REQUIRE(alone.size() == 1);
    CHECK(alone.front().name == "a");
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
                       "let wrong: i64 = \"x\"\n"
                       "let needy = wrong\n"
                       "let fs = [fun (x: i64) -> x]\n");
    CHECK(test.names()
          == Texts { "Tools: module",
                     "ls: function list<str> -> result<unit, Error>",
                     "A: value str",
                     "A: environment",
                     "P: type",
                     "M: module",
                     "fs: value list<i64 -> i64>" });

    // What it opens can hide a command, too.
    test.files.addFile(TestConfig::Config, "import Tools\nopen Tools\nlet z = limit\n");
    CHECK(test.names()
          == Texts {
              "Tools: module", "Row: type", "limit: value i64", "ls: function str -> str", "z: value i64" });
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
    auto const frontEnd = PromptFrontEnd { Catalogue::builtIn(), files, { "/lib" } };
    auto const found = frontEnd.configFiles("/work/.local-env.endo");
    REQUIRE(found.has_value());
    auto const paths = *found
                       | std::views::transform([](auto const& file) { return file.path.generic_string(); })
                       | std::ranges::to<std::vector>();
    CHECK(paths == Texts { "/work/.local-env.endo", "/else/Linked.endo", "/else/Near.endo" });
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
        auto const files = test.frontEnd.configFiles(Path);
        REQUIRE(files.has_value());
        CHECK(test.frontEnd.definedNames(*files).value().size() == 1);
        test.finish(**move, {});
        auto const layer = test.frontEnd.openLayer();
        if (isConfigured)
        {
            auto config =
                test.frontEnd.readFile(files->front().text, Path, SessionFile::DirectoryConfig, layer);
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
            auto const leftOut =
                test.frontEnd.readFile(source, "/a/init.endo", SessionFile::Init, Layer::Prompt);
            auto named = std::vector<int>(12, 0);
            for (auto const& [range, reason]: leftOut.leftOut())
                for (auto const line: std::views::iota(range.line, range.endLine + 1))
                    ++named.at(line);
            std::ignore = test.runFile(source);
            CAPTURE(test.messages);
            CHECK(named[9] + named[10] == 0);
            for (auto const line: std::views::iota(1, 9))
            {
                CAPTURE(line);
                auto const hasMark = line != at && line != at + 3;
                auto const isRun = hasMark && test.runs(std::format("mark{}", line));
                CHECK(named.at(static_cast<std::size_t>(line)) == (isRun ? 0 : 1));
            }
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
