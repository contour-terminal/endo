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
             { "export", "env" },
             { "export FOO", "export FOO=value" },
             { "export FOO = 1", "without blanks around the '='" },
             { "export A=x y", "export y=value" },
             { "export -p", "write env" },
             { "export -n A", "unset" },
             { "export PATH+=:/x", R"(export PATH="${PATH}:/x")" },
             { "export 1A=2", "no NAME=value" },
             { "export A=1 A=2", "set twice" },
             { "export A=1 B=$A", "another value" },
             { "export A=1 B=\"x$(echo ${A})\"", "another value" },
             { "export A={a,b}", "put it in quotes" },
             { "export A=(1 + 2)", "let export A" },
             { "export A=1 > f", "no NAME=value" },
             { "export A=1 | cat", "no NAME=value" },
             { "export A=1 &", "background" },
             { "& export A=1", "without '&'" },
             { "ls | export A=1", "on its own" },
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
             { "exit 3 + 1", "in parentheses" },
             { "exit 3 | cat", "takes one number" },
             { "exit abc", "abc" },
             { "exit \"a\"", "expected i64" },
             { "exit &", "background" },
             { "& exit", "without '&'" },
             { "ls | exit", "on its own" },
             { "let f () = exit 3", "only allowed at the top level" },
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
             { "a && b &", "several commands" },
             { "a || b & c", "several commands" },
             { "a | (println) &", "not functions" },
             { "1 + 2 &", "not functions or values" },
             { "1 & make", "not functions or values" },
             { "println \"a\" &", "not functions or values" },
             { "println \"a\" & make", "not functions or values" },
             { "println \"a\" & make", "(& command)?" },
             { "\"a\" |> println & make", "not functions or values" },
             { "exit 3 & echo no", "not functions or values" },
             { "let x = println \"a\" & make", "not functions or values" },
             { "cd / &", "cannot run in the background" },
             { "jobs &", "cannot run in the background" },
             { "a & && b", "expected a command" },
             { "a & ; b", "expected a command" },
             { "let f () = & sleep 1 &", "command of its own" },
             { "if true then & sleep 1 &", "command of its own" },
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
             { "curl http://x/?a=1&b", R"("http://x/?a=1&b")" },
             { "curl http://x/?a=1&b=2 -o f", R"("http://x/?a=1&b=2")" },
             { "& curl http://x/?a=1&b", R"("http://x/?a=1&b")" },
             { "curl http://$SERVER&b", R"("http://$SERVER&b")" },
             { "curl \"http://x\"/?a=1&b", "the whole address in quotes" },
             { "curl http://x/?a=$(date)&b", "the address ends" },
             { "curl http://x/&", "a blank in front of the '&'" },
             { "export U=http://x/?a=1&b", R"("http://x/?a=1&b")" },
             { "U=http://x/?a=1&b make", R"("http://x/?a=1&b")" },
             { "http://x/?a=1&b", R"("http://x/?a=1&b")" },
             { "echo $(curl http://x/?a=1&b)", "the address ends" },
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
             { "cd $(pwd)", R"_(write cd "$(pwd)")_" },
             { "& cd $(pwd)", R"_(write cd "$(pwd)")_" },
             { "cd $HOME $HOME", "only one directory" },
             { "cd ...([\"a\"])", "& cd (dir)" },
             { "ls $(pwd) |> length", R"_(write ls "$(pwd)" |> …)_" },
             { "ls a b |> length", "write (& ls a b)? |> …" },
             { "exit $V", "write exit (parseI64 $V ?| 1)" },
             { "exit $(echo 3)", "write exit (parseI64 $(echo 3) ?| 1)" },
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
             { "echo $(cd /)", "'cd' in '$(…)' would act on the shell itself" },
             { "echo $(cd \"$DIR\" && pwd)", "$(realpath DIR)" },
             { "echo \"$(cd /)\"", "would act on the shell itself" },
             { "let x = $(cd / && pwd)", "would act on the shell itself" },
             { "echo $(& cd /)", "would act on the shell itself" },
             { "echo $(& { A = \"1\" } cd /)", "would act on the shell itself" },
             { "echo $(unset V)", "'unset' in" },
             { "echo $(export A=1)", "'export' in" },
             { "echo $(exit 1)", "'exit' in" },
             { "echo $(source a.endo)", "'source' in" },
             { "echo $(pwd; cd /)", "'cd' in" },
             { "echo $(true && export A=1)", "'export' in" },
             { "echo $(echo $(cd /))", "'cd' in" },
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
             { "fg | cat", "only command of its pipeline" },
             { "unset A | cat", "only command of its pipeline" },
             { "source a.endo | cat", "only command of its pipeline" },
             { "cat a | jobs", "'jobs' reads no input" },
             { "ls | history", "write it first" },
             { "source venv/bin/activate", "source-env" },
             { ". ~/.profile", "source-env" },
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
             { "A=1", "export A=1" },
             { "A=1; echo a", "export A=1" },
             { "A=1 &", "export A=1" },
             { "LC_ALL=C sort names.txt", R"(LC_ALL=C "sort" names.txt)" },
             { "A=1 cd /", "leave them out" },
             { "A=1 exit", "leave them out" },
             { "A=1 A=2 make", "set twice" },
             { "A=1 B=$A make", "another value" },
             { "A=1 make | sh -c x", "write env A=1" },
             { "A=1 > f", "expected a command" },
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
