// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <array>
#include <memory>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/Inference.hpp>
#include <frontend/check/Resolver.hpp>
#include <frontend/check/TestInference.hpp>
#include <frontend/prompt/PromptScope.hpp>
#include <frontend/prompt/TestPrompt.hpp>
#include <frontend/syntax/Printer.hpp>
#include <frontend/syntax/PromptLine.hpp>

/// Functions with `...rest`, which take the words of a line as a command does.

using Catch::Matchers::ContainsSubstring;
using namespace endo::frontend;
using endo::frontend::testing::exportsOf;
using endo::frontend::testing::messages;

namespace
{

/// A prompt with one earlier definition.
class Prompt
{
  public:
    explicit Prompt(std::string_view definition)
    {
        auto const exports = exportsOf({ { .name = "session:1", .source = definition } });
        auto const& session = exports.at("session:1");
        auto const names = session->values | std::views::keys | std::ranges::to<std::vector>();
        std::ignore = _scope.define(session, names, {}, Layer::Prompt);
    }

    /// @return The trees of the parts of a line, whose types fit; or the first message with its hint.
    [[nodiscard]] std::string read(std::string_view line) const
    {
        auto diagnostics = Diagnostics { "" };
        auto parsed = syntax::parseLine(std::string { line }, _scope, diagnostics);
        auto text = std::string {};
        for (auto& part: parsed.parts)
        {
            text += (text.empty() ? "" : " ; ") + print(part.file);
            if (diagnostics.hasErrors())
                break;
            auto resolved = resolve(std::move(part.file),
                                    endo::typedtree::FileKind::Session,
                                    Catalogue::builtIn(),
                                    {},
                                    diagnostics,
                                    PropertyAccess::Full,
                                    &_scope.table());
            auto const imported = _scope.exportsFor(resolved);
            std::ignore = infer(std::move(resolved), Catalogue::builtIn(), imported, diagnostics);
        }
        if (auto const all = diagnostics.all(); !all.empty())
            return all.front().message + " -> " + all.front().hint;
        return text;
    }

  private:
    PromptScope _scope { Catalogue::builtIn() };
};

struct Case
{
    std::string_view line;
    std::string_view tree;
};

} // namespace

TEST_CASE("PromptAlias: the words are one list", "[frontend][prompt][alias]")
{
    auto const prompt = Prompt { "let ll ...args = & exa -l ...args\n" };
    for (auto const& [line, tree]: std::to_array<Case>({
             { .line = "ll", .tree = "(call ll (list))" },
             { .line = "ll -a src", .tree = "(call ll (words -a src))" },
             { .line = "ll --color=auto a.b/c", .tree = "(call ll (words --color=auto a.b/c))" },
             { .line = R"(ll "a b" 'c *.d')", .tree = R"((call ll (words (word "a b") (word "c *.d"))))" },
             { .line = "ll *.cpp", .tree = "(call ll (words (word (glob *) .cpp)))" },
             { .line = "ll {a,b}", .tree = "(call ll (words (word (braces {a,b}))))" },
             { .line = "ll .", .tree = "(call ll (words .))" },
             { .line = "ll ./x", .tree = "(call ll (words ./x))" },
             { .line = "ll .git", .tree = "(call ll (words .git))" },
             { .line = "ll ~/src", .tree = "(call ll (words (word (home) /src)))" },
             { .line = "ll (1 + 2)", .tree = "(call ll (words (value (+ 1 2))))" },
             { .line = "ll ...([\"a\"])", .tree = "(call ll (words (splat (list \"a\"))))" },
         }))
    {
        CAPTURE(line);
        CHECK(prompt.read(line) == tree);
    }
    // They are read as those of a command.
    auto const words = [&](std::string const& text) {
        auto const command = prompt.read("exa " + text);
        auto const start = std::string_view { "(command (run exa " };
        REQUIRE(command.starts_with(start));
        return "(call ll (words " + command.substr(start.size(), command.size() - start.size() - 2) + "))";
    };
    for (auto const* const text: { "$HOME",
                                   "\"$HOME/a\"",
                                   "$(date)",
                                   "a$(date)",
                                   "$(echo a b) c",
                                   "$?",
                                   "a//b",
                                   ".*",
                                   "?.txt",
                                   "? a",
                                   ".. b" })
    {
        CAPTURE(text);
        CHECK(prompt.read(std::string { "ll " } + text) == words(text));
    }
}

TEST_CASE("PromptAlias: a function in a module", "[frontend][prompt][alias]")
{
    auto const prompt = Prompt { "module Tools =\n    let ll ...args = & exa -l ...args\n" };
    CHECK(prompt.read("Tools.ll .git").ends_with("(words .git))"));
}

TEST_CASE("PromptAlias: where the words end", "[frontend][prompt][alias]")
{
    auto const prompt = Prompt { "let ll ...args = & exa -l ...args\n" };
    for (auto const& [line, tree]: std::to_array<Case>({
             { .line = "ll -a && echo b", .tree = "(call ll (words -a)) ; (command (run echo b))" },
             { .line = "ll; ll a || ll b",
               .tree = "(call ll (list)) ; (call ll (words a)) ; (call ll (words b))" },
             { .line = "ll -a # all", .tree = "(call ll (words -a))" },
             { .line = "& ll -a", .tree = "(command (run ll -a))" },
             // In an expression it is called like every function.
             { .line = "let a = ll \"a\" \"b\"", .tree = "(let a (call ll \"a\" \"b\"))" },
         }))
    {
        CAPTURE(line);
        CHECK(prompt.read(line) == tree);
    }
    CHECK_THAT(prompt.read("ll |> ignore"), ContainsSubstring("(|> (call ll (list)) ignore)"));
}

TEST_CASE("PromptAlias: parameters in front of the list", "[frontend][prompt][alias]")
{
    auto const prompt = Prompt { "let at (dir: str) ...rest = & ls (dir) ...rest\n" };
    for (auto const& [line, tree]: std::to_array<Case>({
             { .line = "at src -a", .tree = "(call at \"src\" (words -a))" },
             { .line = "at src", .tree = "(call at \"src\" (list))" },
             { .line = R"(at "my dir" *.c)", .tree = R"((call at "my dir" (words (word (glob *) .c))))" },
             { .line = "at (\"a\" + \"b\") c", .tree = "(call at (+ \"a\" \"b\") (words c))" },
         }))
    {
        CAPTURE(line);
        CHECK(prompt.read(line) == tree);
    }
    for (auto const* const line: { "at *.c", "at $(pwd)", "at {a,b}", "at ...([\"a\"])" })
    {
        CAPTURE(line);
        CHECK_THAT(prompt.read(line), ContainsSubstring("'at' takes one argument here"));
    }
    CHECK_FALSE(prompt.read("at \"$DIR\" a").contains("->"));
    CHECK_THAT(prompt.read("at $DIR a"), ContainsSubstring("needs one word here, but $DIR is empty"));

    // Words are texts, so another type does not fit.
    auto const numbers = Prompt { "let twice (n: i64) ...rest = n * 2 + length (rest: list<str>)\n" };
    CHECK_THAT(numbers.read("twice 4 a"), ContainsSubstring("expected i64, got str"));
    CHECK(numbers.read("twice (4) a") == "(call twice 4 (words a))");
}

TEST_CASE("PromptAlias: what needs a program", "[frontend][prompt][alias]")
{
    auto const prompt = Prompt { "let ll ...args = & exa -l ...args\n" };
    for (auto const& [line, hint]: std::to_array<Case>({
             { .line = "ll | grep a", .tree = "write & exa -l | grep a" },
             { .line = "ll -a > f", .tree = "write & exa -l -a > f" },
             { .line = "ll < f", .tree = "write & exa -l < f" },
             { .line = "ll a &", .tree = "write & exa -l a &" },
         }))
    {
        CAPTURE(line);
        CHECK(prompt.read(line)
              == "'ll' is a function, and '|', '&' and redirects need a program -> " + std::string { hint });
    }
    // Here the program is not known.
    for (auto const* const definition: { "let ll ...args = & a | b ...args\n",
                                         "let ll ...args = & a ...args b\n",
                                         "let ll ...args = println (length (args: list<str>))\n",
                                         "let ll (x: str) ...args = & a (x) ...args\n" })
    {
        CAPTURE(definition);
        CHECK_THAT(Prompt { definition }.read("ll a | b"),
                   ContainsSubstring("write the program that the function runs"));
    }
}

TEST_CASE("PromptAlias: a program behind '|' with the name of a function", "[frontend][prompt][alias]")
{
    auto const prompt = Prompt { "let sort ...args = & sort -r ...args\nlet f a = a\n" };
    for (auto const* const line: { "echo a | sort", "echo a | sort -n | wc", "echo $(echo a | sort)" })
    {
        CAPTURE(line);
        CHECK(prompt.read(line)
              == "a function with '...rest' is not used behind a '|'; this runs the program 'sort' -> if you "
                 "mean "
                 "the program, write '&' in front of the command");
    }
    for (auto const* const line:
         { "& echo a | sort", "echo a | wc", "echo sort | cat", "echo a | 'sort'", "sort a" })
    {
        CAPTURE(line);
        CHECK_FALSE(prompt.read(line).contains("->"));
    }
    CHECK(prompt.read("echo a | f") == "'f' is a function, but this runs the program 'f' -> write | (f)");
    CHECK(prompt.read("echo a | f b | wc")
          == "'f' is a function, but this runs the program 'f' -> write | (f …)");
    CHECK(Prompt { "let now2 () = 3\n" }.read("echo a | now2")
          == "'now2' is a function, but this runs the program 'now2' -> it reads no input; if you mean the "
             "program, write '&' in front of the command");
    // Those of the library have names that programs have, too.
    CHECK_FALSE(prompt.read("echo a | head").contains("->"));
    CHECK_FALSE(prompt.read("echo a | toUpper").contains("->"));
}

TEST_CASE("PromptAlias: a name of the user comes before a command", "[frontend][prompt][alias]")
{
    auto const prompt = Prompt { "let ls ...args = & exa ...args\n" };
    CHECK(prompt.read("ls -a") == "(call ls (words -a))");
    CHECK(prompt.read("ls") == "(call ls (list))");
    CHECK(prompt.read("& ls -a") == "(command (run ls -a))");
}

TEST_CASE("PromptAlias: the tree of a call", "[frontend][prompt][alias]")
{
    auto runner = endo::frontend::testing::PromptRunner {};
    runner.define("let ll ...args = & echo ...args");
    auto const contains = [&](std::string_view line, std::vector<std::string_view> const& parts) {
        auto const text = runner.run(line);
        CAPTURE(line, text);
        for (auto const part: parts)
            CHECK_THAT(text, ContainsSubstring(std::string { part }));
        return text;
    };
    auto const plain = contains("ll -a \"x y\"", { "\"-a\"", "\"x y\"" });
    CHECK_FALSE(plain.contains("flatten"));
    // The `Error` of the function decides, and an `Ok ()` is not shown.
    CHECK_FALSE(plain.contains("Prompt.show"));
    CHECK(plain.contains("exitWith"));

    auto const pattern = contains("ll *.cpp", { "Prompt.expand", "\"*.cpp\"" });
    CHECK_FALSE(pattern.contains("flatten"));
    CHECK_FALSE(contains("ll '*.cpp'", { "\"*.cpp\"" }).contains("Prompt.expand"));
    std::ignore = contains("ll a b*c ~/x", { "flatten", "Prompt.expand", "Command.home" });
    std::ignore = contains("ll a $(date) b", { "flatten", "Prompt.words" });
    // Both words have the output of one run.
    auto const twice = contains("ll {a,b}$(date)", { "(command capture" });
    CHECK(twice.find("(command capture") == twice.rfind("(command capture"));
    std::ignore = contains("ll {a,b}x", { "\"ax\"", "\"bx\"" });
    std::ignore = contains("ll (1 + 2)", { "toText" });
    CHECK_THAT(runner.run("ll x{1..z}"), ContainsSubstring("counts from one integer or letter to another"));
    CHECK_THAT(runner.run("ll -a && echo b"), ContainsSubstring("(tree "));
}
