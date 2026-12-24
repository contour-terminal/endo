// SPDX-License-Identifier: Apache-2.0
// `export`, `exit`, `NAME=value`, `&` at the end, and the commands that only the prompt has.
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <array>
#include <string>
#include <string_view>

#include <frontend/catalogue/BuiltinCommands.hpp>
#include <frontend/prompt/TestPrompt.hpp>
#include <typedtree/Tree.hpp>

using Catch::Matchers::ContainsSubstring;
using namespace endo::frontend;
using namespace endo::frontend::testing;

namespace
{

/// @return The shape of the trees of a line, typed into a new prompt; or the messages.
[[nodiscard]] std::string shapeOfLine(std::string_view line)
{
    return shapeOfText(PromptRunner {}.run(line));
}

/// @return Whether a result of shapeOfLine() is a message, which starts with its place.
[[nodiscard]] bool isMistake(std::string_view shape)
{
    return !shape.starts_with('(');
}

/// A line, and a text that its message or hint has.
struct Mistake
{
    std::string_view line;
    std::string_view contains;
};

} // namespace

TEST_CASE("PromptCommands: export", "[frontend][prompt][commands]")
{
    auto const one = shapeOfLine("export A=1");
    CHECK_THAT(one, ContainsSubstring(R"((builtin "Env.set"))"));
    CHECK_THAT(one, ContainsSubstring(R"((string "A") (string "1"))"));
    auto const two = shapeOfLine("export A=1 B=$HOME");
    CHECK_THAT(two, ContainsSubstring(R"((tuple (string "1"))"));
    CHECK_THAT(two, ContainsSubstring(R"((string "A"))"));
    CHECK_THAT(two, ContainsSubstring(R"((string "B"))"));
    CHECK_THAT(two, ContainsSubstring(R"((string "HOME"))"));
    CHECK_THAT(shapeOfLine("export A=*.c"), ContainsSubstring(R"((string "A") (string "*.c"))"));
    CHECK_THAT(shapeOfLine("export A="), ContainsSubstring(R"((string "A") (string ""))"));
    CHECK_THAT(shapeOfLine("export A=\"x y\""), ContainsSubstring(R"((string "A") (string "x y"))"));
    CHECK_THAT(shapeOfLine("export A=b=c"), ContainsSubstring(R"((string "A") (string "b=c"))"));

    // All values are computed before the first variable is set.
    auto const values = shapeOfLine("export A=1 B=$(printenv A)");
    CHECK(values.find("printenv") < values.find(R"((builtin "Env.set"))"));

    // `~` counts at the start and behind each `:`, but not in quotes.
    auto const countHomes = [](std::string const& text) {
        auto count = 0;
        for (auto at = text.find("(builtin \"Command.home\")"); at != std::string::npos;
             at = text.find("(builtin \"Command.home\")", at + 1))
            ++count;
        return count;
    };
    CHECK(countHomes(shapeOfLine("export P=~/bin:~/x")) == 2);
    CHECK(countHomes(shapeOfLine("export P=~/bin:$PATH")) == 1);
    CHECK(countHomes(shapeOfLine("export P=/a:~")) == 1);
    CHECK(countHomes(shapeOfLine("export P='~/bin'")) == 0);
    CHECK(countHomes(shapeOfLine("export P=~\"/bin\"")) == 0);
    CHECK(countHomes(shapeOfLine("export P=a~/b")) == 0);
}

TEST_CASE("PromptCommands: mistakes around export", "[frontend][prompt][commands]")
{
    for (auto const& [line, contains]: std::to_array<Mistake>({
             { .line = "export", .contains = "env" },
             { .line = "export FOO", .contains = "export FOO=value" },
             { .line = "export FOO = 1", .contains = "without blanks around the '='" },
             { .line = "export A=x y", .contains = "export y=value" },
             { .line = "export -p", .contains = "write env" },
             { .line = "export -n A", .contains = "unset" },
             { .line = "export PATH+=:/x", .contains = R"(export PATH="${PATH}:/x")" },
             { .line = "export 1A=2", .contains = "no NAME=value" },
             { .line = "export A=1 A=2", .contains = "set twice" },
             { .line = "export A=1 B=$A", .contains = "another value" },
             { .line = "export A=1 B=\"x$(echo ${A})\"", .contains = "another value" },
             { .line = "export A={a,b}", .contains = "put it in quotes" },
             { .line = "export A=(1 + 2)", .contains = "let export A" },
             { .line = "export A=1 > f", .contains = "no NAME=value" },
             { .line = "export A=1 | cat", .contains = "no NAME=value" },
             { .line = "export A=1 &", .contains = "background" },
             { .line = "& export A=1", .contains = "without '&'" },
             { .line = "ls | export A=1", .contains = "on its own" },
         }))
    {
        CAPTURE(line);
        CHECK_THAT(shapeOfLine(line), ContainsSubstring(std::string { contains }));
        CHECK(isMistake(shapeOfLine(line)));
    }
    CHECK_FALSE(isMistake(shapeOfLine("export PATH=$PATH:/x")));
    CHECK_FALSE(isMistake(shapeOfLine("export A=1; export B=$A")));
}

TEST_CASE("PromptCommands: exit", "[frontend][prompt][commands]")
{
    CHECK_THAT(shapeOfLine("exit 3"), ContainsSubstring(R"((builtin "exit"))"));
    CHECK_THAT(shapeOfLine("exit 3"), ContainsSubstring("(int 3)"));
    CHECK_THAT(shapeOfLine("exit"), ContainsSubstring(R"((builtin "Prompt.lastExitCode")"));
    CHECK(shapeOfLine("exit") == shapeOfLine("exit $?"));
    CHECK(shapeOfLine("exit # a") == shapeOfLine("exit"));
    CHECK_THAT(shapeOfLine("exit (1 + 2)"), ContainsSubstring("(arith"));
    CHECK_THAT(shapeOfLine("exit -1"), ContainsSubstring(R"((builtin "exit"))"));
    CHECK_THAT(PromptRunner({ PartEnd::Failed }).run("ls a || exit 3"),
               ContainsSubstring(R"((builtin "exit")"));
    CHECK_THAT(PromptRunner {}.run("ls a || exit 3"), ContainsSubstring("skipped"));
    for (auto const& [line, contains]: std::to_array<Mistake>({
             { .line = "exit 3 + 1", .contains = "in parentheses" },
             { .line = "exit 3 | cat", .contains = "takes one number" },
             { .line = "exit abc", .contains = "abc" },
             { .line = "exit \"a\"", .contains = "expected i64" },
             { .line = "exit &", .contains = "background" },
             { .line = "& exit", .contains = "without '&'" },
             { .line = "ls | exit", .contains = "on its own" },
             { .line = "let f () = exit 3", .contains = "only allowed at the top level" },
         }))
    {
        CAPTURE(line);
        CHECK_THAT(shapeOfLine(line), ContainsSubstring(std::string { contains }));
        CHECK(isMistake(shapeOfLine(line)));
    }
}

TEST_CASE("PromptCommands: a command in the background", "[frontend][prompt][commands]")
{
    CHECK_THAT(shapeOfLine("sleep 9 &"), ContainsSubstring("(command print background"));
    CHECK_THAT(shapeOfLine("& sleep 9 &"), ContainsSubstring("(command print background"));
    CHECK_THAT(shapeOfLine("a | b 2>&1 > f &"), ContainsSubstring("(command print background"));
    CHECK_THAT(shapeOfLine("ls &"), ContainsSubstring("(command print background"));
    CHECK_THAT(shapeOfLine("a &> f"), !ContainsSubstring("background"));

    auto const both = shapeOfLine("sleep 9 & date");
    CHECK_THAT(both, ContainsSubstring("(command print background"));
    CHECK(both.find("(command print ", both.find("background")) != std::string::npos);
    CHECK(shapeOfLine("sleep 9 &\ndate") == both);
    CHECK_THAT(shapeOfLine("ls & a |> f"), !ContainsSubstring("takes one folder"));
    CHECK_THAT(shapeOfLine("a & //bin/ls b"), ContainsSubstring("//bin/ls"));
    CHECK_THAT(shapeOfLine("a & b & wait"), ContainsSubstring(R"((builtinCommand "wait")"));
    CHECK_THAT(shapeOfLine("sleep 9\n& date"), !ContainsSubstring("background"));

    for (auto const& [line, contains]: std::to_array<Mistake>({
             { .line = "a && b &", .contains = "several commands" },
             { .line = "a || b & c", .contains = "several commands" },
             { .line = "a | (println) &", .contains = "not functions" },
             { .line = "1 + 2 &", .contains = "not functions or values" },
             { .line = "1 & make", .contains = "not functions or values" },
             { .line = "println \"a\" &", .contains = "not functions or values" },
             { .line = "println \"a\" & make", .contains = "not functions or values" },
             { .line = "println \"a\" & make", .contains = "(& command)?" },
             { .line = "\"a\" |> println & make", .contains = "not functions or values" },
             { .line = "exit 3 & echo no", .contains = "not functions or values" },
             { .line = "let x = println \"a\" & make", .contains = "not functions or values" },
             { .line = "cd / &", .contains = "cannot run in the background" },
             { .line = "jobs &", .contains = "cannot run in the background" },
             { .line = "a & && b", .contains = "expected a command" },
             { .line = "a & ; b", .contains = "expected a command" },
             { .line = "let f () = & sleep 1 &", .contains = "command of its own" },
             { .line = "if true then & sleep 1 &", .contains = "command of its own" },
         }))
    {
        CAPTURE(line);
        CHECK_THAT(shapeOfLine(line), ContainsSubstring(std::string { contains }));
        CHECK(isMistake(shapeOfLine(line)));
    }
    auto prompt = PromptRunner {};
    prompt.define("let now2 () = 3");
    CHECK_THAT(prompt.run("now2 &"), ContainsSubstring("not functions"));
    CHECK_THAT(prompt.run("now2 & make"), ContainsSubstring("not functions"));
    prompt.define("let log2 (a: str) (b: str) = 1");
    CHECK_THAT(prompt.run("log2 \"x\" & make"), ContainsSubstring("not functions"));
    CHECK_THAT(prompt.run("log2 \"x\" (& make)"), !ContainsSubstring("not functions"));
}

TEST_CASE("PromptCommands: an address in front of '&'", "[frontend][prompt][commands]")
{
    for (auto const& [line, contains]: std::to_array<Mistake>({
             { .line = "curl http://x/?a=1&b", .contains = R"("http://x/?a=1&b")" },
             { .line = "curl http://x/?a=1&b=2 -o f", .contains = R"("http://x/?a=1&b=2")" },
             { .line = "& curl http://x/?a=1&b", .contains = R"("http://x/?a=1&b")" },
             { .line = "curl http://$SERVER&b", .contains = R"("http://$SERVER&b")" },
             { .line = "curl \"http://x\"/?a=1&b", .contains = "the whole address in quotes" },
             { .line = "curl http://x/?a=$(date)&b", .contains = "the address ends" },
             { .line = "curl http://x/&", .contains = "a blank in front of the '&'" },
             { .line = "export U=http://x/?a=1&b", .contains = R"("http://x/?a=1&b")" },
             { .line = "U=http://x/?a=1&b make", .contains = R"("http://x/?a=1&b")" },
             { .line = "http://x/?a=1&b", .contains = R"("http://x/?a=1&b")" },
             { .line = "echo $(curl http://x/?a=1&b)", .contains = "the address ends" },
         }))
    {
        CAPTURE(line);
        CHECK_THAT(shapeOfLine(line), ContainsSubstring(std::string { contains }));
        CHECK(isMistake(shapeOfLine(line)));
    }
    for (auto const* const line: { "a&b",
                                   "curl http://x/ & b",
                                   "curl http://x/ &",
                                   "curl \"http://x/?a=1&b\"",
                                   "curl \"http://x/\"& b",
                                   "curl 'http://x/?a=1&b'& b",
                                   "curl http://x/&>f",
                                   "curl http://x/&&b" })
    {
        CAPTURE(line);
        CHECK_FALSE(isMistake(shapeOfLine(line)));
    }
}

TEST_CASE("PromptCommands: one word is needed", "[frontend][prompt][commands]")
{
    for (auto const& [line, contains]: std::to_array<Mistake>({
             { .line = "cd $(pwd)", .contains = R"_(write cd "$(pwd)")_" },
             { .line = "& cd $(pwd)", .contains = R"_(write cd "$(pwd)")_" },
             { .line = "cd $HOME $HOME", .contains = "only one directory" },
             { .line = "cd ...([\"a\"])", .contains = "& cd (dir)" },
             { .line = "ls $(pwd) |> length", .contains = R"_(write ls "$(pwd)" |> …)_" },
             { .line = "ls a b |> length", .contains = "write (& ls a b)? |> …" },
             { .line = "exit $V", .contains = "write exit (parseI64 $V ?| 1)" },
             { .line = "exit $(echo 3)", .contains = "write exit (parseI64 $(echo 3) ?| 1)" },
         }))
    {
        CAPTURE(line);
        auto const shape = shapeOfLine(line);
        CHECK_THAT(shape, ContainsSubstring(std::string { contains }));
        CHECK(isMistake(shape));
        CHECK(std::ranges::count(shape, '\n') == 1);
    }
    for (auto const* const line: { "cd \"$(pwd)\"",
                                   "cd \"$HOME\"",
                                   "cd $HOME",
                                   "cd ${HOME}",
                                   "source $F",
                                   "ls $HOME |> length",
                                   "ls \"$(pwd)\" |> length",
                                   "exit (parseI64 $V ?| 1)",
                                   "exit (parseI64 $(echo 3) ?| 1)" })
    {
        CAPTURE(line);
        CHECK_FALSE(isMistake(shapeOfLine(line)));
    }
    auto prompt = PromptRunner {};
    prompt.define("let ll (a: str) ...args = & echo (a) ...args");
    CHECK_THAT(prompt.run("ll $(pwd) b"), ContainsSubstring(R"_(write "$(pwd)" for one text)_"));
    CHECK_THAT(prompt.run("ll *.c b"), ContainsSubstring("put it in"));
}

TEST_CASE("PromptCommands: what acts on the shell gives nothing to a function",
          "[frontend][prompt][commands]")
{
    for (auto const* const line:
         { "source a.endo |> println", "cd / |> println", "unset A |> println", "& fg |> println" })
    {
        CAPTURE(line);
        CHECK_THAT(shapeOfLine(line), ContainsSubstring("cannot give its output to a function"));
    }
    CHECK_FALSE(isMistake(shapeOfLine("jobs |> println")));
}

TEST_CASE("PromptCommands: what changes the shell does not run in '$(…)'", "[frontend][prompt][commands]")
{
    for (auto const& [line, contains]: std::to_array<Mistake>({
             { .line = "echo $(cd /)", .contains = "'cd' in '$(…)' would act on the shell itself" },
             { .line = "echo $(cd \"$DIR\" && pwd)", .contains = "$(realpath DIR)" },
             { .line = "echo \"$(cd /)\"", .contains = "would act on the shell itself" },
             { .line = "let x = $(cd / && pwd)", .contains = "would act on the shell itself" },
             { .line = "echo $(& cd /)", .contains = "would act on the shell itself" },
             { .line = "echo $(& { A = \"1\" } cd /)", .contains = "would act on the shell itself" },
             { .line = "echo $(unset V)", .contains = "'unset' in" },
             { .line = "echo $(export A=1)", .contains = "'export' in" },
             { .line = "echo $(exit 1)", .contains = "'exit' in" },
             { .line = "echo $(source a.endo)", .contains = "'source' in" },
             { .line = "echo $(pwd; cd /)", .contains = "'cd' in" },
             { .line = "echo $(true && export A=1)", .contains = "'export' in" },
             { .line = "echo $(echo $(cd /))", .contains = "'cd' in" },
         }))
    {
        CAPTURE(line);
        CHECK_THAT(shapeOfLine(line), ContainsSubstring(std::string { contains }));
        CHECK(isMistake(shapeOfLine(line)));
    }
    for (auto const* const line:
         { "echo $(jobs)", "echo $(echo cd)", "echo $(\"cd\" /)", "echo $(realpath .)" })
    {
        CAPTURE(line);
        CHECK_FALSE(isMistake(shapeOfLine(line)));
    }
}

TEST_CASE("PromptCommands: the commands that only the prompt has", "[frontend][prompt][commands]")
{
    for (auto const& command: BuiltinCommands)
    {
        CAPTURE(command.name);
        auto const isRewritten = command.name == "exit" || command.name == "export" || command.name == "set";
        CHECK((command.use == CommandUse::PromptOnly && !isRewritten)
              == endo::typedtree::isPromptCommand(command.name));
        if (endo::typedtree::isPromptCommand(command.name))
            CHECK_THAT(shapeOfLine(std::string { command.name }),
                       ContainsSubstring("(builtinCommand \"" + std::string { command.name } + "\""));
    }
    CHECK_THAT(shapeOfLine("unset A B"), ContainsSubstring(R"((string "A") (string "B"))"));
    CHECK_THAT(shapeOfLine("jobs | cat"), ContainsSubstring(R"((builtinCommand "jobs")"));
    CHECK_THAT(shapeOfLine("fg %1"), ContainsSubstring(R"((string "%1"))"));
    CHECK_FALSE(isMistake(shapeOfLine("source $F")));
    CHECK_FALSE(isMistake(shapeOfLine("source ~/a.endo")));
    CHECK_FALSE(isMistake(shapeOfLine(". \"a b.endo\"")));
    for (auto const& [line, contains]: std::to_array<Mistake>({
             { .line = "fg | cat", .contains = "only command of its pipeline" },
             { .line = "unset A | cat", .contains = "only command of its pipeline" },
             { .line = "source a.endo | cat", .contains = "only command of its pipeline" },
             { .line = "cat a | jobs", .contains = "'jobs' reads no input" },
             { .line = "ls | history", .contains = "write it first" },
             { .line = "source venv/bin/activate", .contains = "source-env" },
             { .line = ". ~/.profile", .contains = "source-env" },
         }))
    {
        CAPTURE(line);
        CHECK_THAT(shapeOfLine(line), ContainsSubstring(std::string { contains }));
        CHECK(isMistake(shapeOfLine(line)));
    }
}

TEST_CASE("PromptCommands: 'source' and 'dirconfig' only stand in top-level code",
          "[frontend][prompt][commands]")
{
    for (auto const* const line: { "source a.endo",
                                   "if true then & source \"a.endo\"",
                                   "for x in [\"a.endo\"] do & source (x)",
                                   "dirconfig allow",
                                   "let f () = & jobs" })
    {
        CAPTURE(line);
        CHECK_FALSE(isMistake(shapeOfLine(line)));
    }
    for (auto const* const line: { "let load f = & source (f)",
                                   "let f () = & . \"a.endo\"",
                                   "let f = fun x -> & source (x)",
                                   "let x = lazy (& source \"a.endo\")",
                                   "let f () = & dirconfig allow" })
    {
        CAPTURE(line);
        CHECK_THAT(shapeOfLine(line), ContainsSubstring("cannot run in a function"));
    }
    for (auto const* const line:
         { "module M =\n    let x = & source \"a.endo\"", "module M =\n    let x = (& dirconfig allow)" })
    {
        CAPTURE(line);
        CHECK_THAT(shapeOfLine(line), ContainsSubstring("cannot run in a module"));
    }
    CHECK_THAT(shapeOfLine("module M =\n    let f () = & source \"a.endo\""),
               ContainsSubstring("cannot run in a function"));
}

TEST_CASE("PromptCommands: variables of a command", "[frontend][prompt][commands]")
{
    CHECK(shapeOfLine("A=1 B=\"x y\" make") == shapeOfLine(R"(& { A = "1"; B = "x y" } make)"));
    CHECK(shapeOfLine("A= make") == shapeOfLine(R"(& { A = "" } make)"));
    CHECK_THAT(shapeOfLine("A=$HOME/x make"), ContainsSubstring("(set \"A\""));
    CHECK_FALSE(isMistake(shapeOfLine("A=1 make $A")));
    CHECK_THAT(shapeOfLine("A=1 make &"), ContainsSubstring("background"));
    CHECK_FALSE(isMistake(shapeOfLine("LC_ALL=C make | sort |> println")));
    CHECK_THAT(PromptRunner({ PartEnd::Failed }).run("a || A=1 b"), ContainsSubstring("(set \"A\""));
    for (auto const& [line, contains]: std::to_array<Mistake>({
             { .line = "A=1", .contains = "export A=1" },
             { .line = "A=1; echo a", .contains = "export A=1" },
             { .line = "A=1 &", .contains = "export A=1" },
             { .line = "LC_ALL=C sort names.txt", .contains = R"(LC_ALL=C "sort" names.txt)" },
             { .line = "A=1 cd /", .contains = "leave them out" },
             { .line = "A=1 exit", .contains = "leave them out" },
             { .line = "A=1 A=2 make", .contains = "set twice" },
             { .line = "A=1 B=$A make", .contains = "another value" },
             { .line = "A=1 make | sh -c x", .contains = "write env A=1" },
             { .line = "A=1 > f", .contains = "expected a command" },
         }))
    {
        CAPTURE(line);
        CHECK_THAT(shapeOfLine(line), ContainsSubstring(std::string { contains }));
        CHECK(isMistake(shapeOfLine(line)));
    }
    auto prompt = PromptRunner {};
    prompt.define("let ll () = 3");
    CHECK_THAT(prompt.run("A=1 ll"), ContainsSubstring(R"(A=1 "ll")"));
    prompt.define("let x = 1");
    CHECK_THAT(prompt.run("x=3"), ContainsSubstring("x <- …"));
}
