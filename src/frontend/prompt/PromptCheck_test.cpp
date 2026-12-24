// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <array>
#include <string>
#include <string_view>

#include <frontend/prompt/TestPrompt.hpp>
#include <frontend/syntax/TestHereDocuments.hpp>

using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::StartsWith;
using namespace endo::frontend;
using namespace endo::frontend::testing;

namespace
{

/// @return The shape of the tree of a single part, typed into a new prompt; or the messages.
[[nodiscard]] std::string shapeOfLine(std::string_view line)
{
    return shapeOfText(PromptRunner {}.run(line));
}

constexpr auto Leaves = std::string_view {
    R"((exitWith function (case "Error" (record ("code" "message") (int 1) (string "")))))"
};

} // namespace

TEST_CASE("PromptCheck: what a line defines outlives it", "[frontend][prompt][tree]")
{
    auto prompt = PromptRunner {};
    auto const first = prompt.run("let x = 1");
    CHECK_THAT(first, StartsWith("(tree 4 \"\" session \"session:1\""));
    CHECK_THAT(first, ContainsSubstring("(value 0 \"x\" outlivesCommand"));
    auto const second = prompt.run("x + 1");
    CHECK_THAT(second, ContainsSubstring("(import \"session:1\" \"x\" (type"));
    CHECK_THAT(shapeOfText(second), ContainsSubstring("(callDirect (builtin \"Prompt.show\")"));
    CHECK_THAT(shapeOfText(second), ContainsSubstring("(import \"session:1\" \"x\" (typeArgs)) (int 1)"));
}

TEST_CASE("PromptCheck: a later line assigns to a variable", "[frontend][prompt][tree]")
{
    auto prompt = PromptRunner {};
    CHECK_THAT(prompt.run("let mut n = 0"), ContainsSubstring("outlivesCommand"));
    auto const text = prompt.run("n <- 5");
    CHECK_THAT(text, ContainsSubstring("(import \"session:1\" \"n\" mutable"));
    CHECK_THAT(shapeOfText(text), ContainsSubstring("(assign (import \"session:1\" \"n\") (int 5))"));
    CHECK_THAT(shapeOfText(text), !ContainsSubstring("Env.set"));
    prompt.define("let k = 0");
    CHECK_THAT(prompt.run("k <- 5"), ContainsSubstring("this cannot be changed"));

    // Programs see the new value of an exported one, too.
    prompt.define("let export mut X = \"a\"");
    auto const exported = shapeOfText(prompt.run("X <- \"b\""));
    CHECK_THAT(exported, ContainsSubstring("(assign (import \"session:5\" \"X\") (string \"b\"))"));
    CHECK_THAT(
        exported,
        ContainsSubstring("(builtin \"Env.set\") tail (typeArgs) (string \"X\") (import \"session:5\"")
            || ContainsSubstring("(builtin \"Env.set\") (typeArgs) (string \"X\") (import \"session:5\""));
}

TEST_CASE("PromptCheck: commands", "[frontend][prompt][tree]")
{
    auto const text = PromptRunner {}.run("ls | head -n 3 && echo done");
    auto const first = shapeOfText(text.substr(0, text.find("(tree", 1)));
    CHECK(first == shapeOf("& ls | head -n 3"));
    CHECK_THAT(first, ContainsSubstring("(match") && ContainsSubstring("exitWith function"));
    CHECK_THAT(text, ContainsSubstring("session \"session:2\"") && ContainsSubstring("\"done\""));
    CHECK_THAT(PromptRunner({ PartEnd::Failed }).run("false && echo done"), ContainsSubstring("skipped"));
}

TEST_CASE("PromptCheck: truth values decide", "[frontend][prompt][tree]")
{
    auto prompt = PromptRunner {};
    prompt.define("let x = 4");
    auto const text = prompt.run("x > 3 && echo big");
    auto const first = shapeOfText(text.substr(0, text.find("(tree", 1)));
    CHECK_THAT(first, ContainsSubstring("(if (compare gt"));
    CHECK_THAT(first, ContainsSubstring(std::string { Leaves }));
    CHECK_THAT(first, !ContainsSubstring("Prompt.show"));

    CHECK(shapeOfLine("true") == "(main (notChecked) (cleanup)))");
    CHECK_THAT(shapeOfLine("false"), ContainsSubstring(std::string { Leaves }));
    CHECK_THAT(shapeOfLine("env \"HOME\" && ls"),
               ContainsSubstring("a value of type option<str> cannot decide whether the next command runs"));
    CHECK_THAT(prompt.run("x > 3 && println \"big\""), ContainsSubstring("if x > 3 then println \"big\""));
}

TEST_CASE("PromptCheck: what bare values do", "[frontend][prompt][tree]")
{
    constexpr auto Show = std::string_view { "Prompt.show" };
    for (auto const* const line: { "42", "\"a\"", "args", "1 < 2", "Some 1", "[1]", "(1, 2)", "$? + 1" })
    {
        CAPTURE(line);
        CHECK_THAT(shapeOfLine(line), ContainsSubstring(std::string { Show }));
    }
    for (auto const* const line:
         { "()", "println 1", "if 1 < 2 then exit 3", "echo a", "for i in 1..2 do println i" })
    {
        CAPTURE(line);
        CHECK_THAT(shapeOfLine(line), StartsWith("(main") && !ContainsSubstring(std::string { Show }));
    }

    // The `Error` of a result ends the part.
    auto prompt = PromptRunner {};
    prompt.define("let half x = if x % 2 == 0 then Ok (x / 2) else Error \"odd\"");
    CHECK_THAT(shapeOfText(prompt.run("half 4")),
               ContainsSubstring("exitWith function") && ContainsSubstring(std::string { Show }));
    prompt.define("let check x = if x > 2 then Ok () else Error \"small\"");
    CHECK_THAT(shapeOfText(prompt.run("check 4")),
               ContainsSubstring("exitWith function") && !ContainsSubstring(std::string { Show }));

    prompt.define("let f x = x + 1");
    CHECK_THAT(prompt.run("f"), ContainsSubstring("'f' needs an argument: i64 -> i64"));
    prompt.define("let now2 () = 5");
    CHECK_THAT(prompt.run("now2"),
               ContainsSubstring("(callDirect (import") && ContainsSubstring("Prompt.show"));
}

TEST_CASE("PromptCheck: mistakes", "[frontend][prompt][tree]")
{
    CHECK_THAT(shapeOfLine("let mut xs = []"), ContainsSubstring("let mut xs: list<i64> = "));
    CHECK_THAT(shapeOfLine("let mut m = None"), ContainsSubstring("let mut m: option<i64> = "));
    CHECK_THAT(shapeOfLine("let f x = match x with | 1 -> 2"),
               ContainsSubstring("not every value has an arm"));
    CHECK_THAT(shapeOfLine("let private x = 1"), ContainsSubstring("'private' has no meaning at the prompt"));
    CHECK_THAT(shapeOfLine("let f x requires x > 0 = x + 1"),
               ContainsSubstring("'requires' is not supported yet"));
    // Nothing checks the effects of a line yet, so none may promise any.
    CHECK_THAT(shapeOfLine("let f (x: i64): unit uses console = println x"),
               ContainsSubstring("'uses' is not supported yet"));
    CHECK_THAT(shapeOfLine("let f (g: i64 -> unit uses console) = g 1"),
               ContainsSubstring("'uses' is not supported yet"));
    CHECK_THAT(shapeOfLine("read name"),
               ContainsSubstring("'read' does not set a variable") && !ContainsSubstring("files"));
}

TEST_CASE("PromptCheck: types of earlier lines", "[frontend][prompt][tree]")
{
    auto prompt = PromptRunner {};
    prompt.define("type Point = { x: i64; y: i64 }");
    prompt.define("let p: Point = { x = 1; y = 2 }");
    // The part names only the second session, but needs the type of the first.
    auto const text = prompt.run("p");
    CHECK_THAT(text, ContainsSubstring("(named \"session:1\" \"Point\")"));
    CHECK_THAT(prompt.run("p.x + \"a\""), !ContainsSubstring("session:"));
    CHECK_THAT(prompt.run("p + 1"), !ContainsSubstring("session:"));
    CHECK_THAT(prompt.run("p.y"), ContainsSubstring("Prompt.show"));
}

TEST_CASE("PromptCheck: a command that ends in a function shows the value", "[frontend][prompt][tree]")
{
    auto prompt = PromptRunner {};
    prompt.define("type P = { t: str }");
    for (auto const* const function: { "lines",
                                       "fun s -> length (lines s)",
                                       "fun s -> Some s",
                                       "fun s -> None",
                                       "fun s -> { t = s }",
                                       "fun s -> s == \"a\"" })
    {
        CAPTURE(function);
        CHECK_THAT(prompt.run(std::format("cat f | ({})", function)), ContainsSubstring("Prompt.show"));
        CHECK_THAT(prompt.run(std::format("& cat f | ({})", function)), ContainsSubstring("Prompt.show"));
    }
    for (auto const* const function: { "trim", "fun s -> println s" })
    {
        CAPTURE(function);
        CHECK_THAT(prompt.run(std::format("cat f | ({})", function)),
                   ContainsSubstring("(tree ") && !ContainsSubstring("Prompt.show"));
    }
    // The command decides, unless its value is a truth value.
    CHECK_THAT(prompt.run("cat f | (lines) && echo a"), ContainsSubstring("Prompt.show"));
    CHECK_THAT(prompt.run("cat f | (fun s -> s == \"a\") && echo a"), !ContainsSubstring("Prompt.show"));

    // Everywhere else nothing changes.
    for (auto const* const line: { "if true then & cat f | (lines)", "let f () = & cat f | (lines)" })
    {
        CAPTURE(line);
        CHECK_THAT(prompt.run(line), !ContainsSubstring("Prompt.show"));
    }
    CHECK_THAT(prompt.run("if true then & cat f | (lines)"), ContainsSubstring("which is not printed"));
    CHECK_THAT(prompt.run("cat f | (fun s -> fun t -> t + s)"), ContainsSubstring("which is not printed"));
    CHECK_THAT(prompt.run("cat f | (lines) | (length)"), ContainsSubstring("(& cat f | (lines))? |> length"));
    CHECK_THAT(prompt.run("(& cat f | (lines))? |> length"), ContainsSubstring("Prompt.show"));
}

TEST_CASE("PromptCheck: bare values with an open type", "[frontend][prompt][tree]")
{
    auto prompt = PromptRunner {};
    for (auto const* const line: { "None", "[]", "Some []", "(None, 1)", "Ok 1" })
    {
        CAPTURE(line);
        CHECK_THAT(prompt.run(line), ContainsSubstring("Prompt.show"));
    }
    // What is kept needs its type.
    CHECK_THAT(prompt.run("let mut xs = []"), ContainsSubstring("write its type"));
    CHECK_THAT(prompt.run("map"), ContainsSubstring("'map' needs an argument: ('a -> 'b) -> list<'a>"));
    CHECK_THAT(prompt.run("fun x -> x"), ContainsSubstring("this function needs an argument: 'a -> 'a"));
}

TEST_CASE("PromptCheck: records of earlier lines by their fields", "[frontend][prompt][tree]")
{
    auto prompt = PromptRunner {};
    prompt.define("type P = { x: i64; y: i64 }");
    prompt.define("let q = { x = 1; y = 2 }");
    prompt.define("let dist p = p.x + p.y");
    CHECK_THAT(prompt.run("dist q"), ContainsSubstring("(import \"session:3\" \"dist\")"));

    SECTION("a hidden type is never taken")
    {
        prompt.define("type P = { x: i64; y: i64 }");
        // The first value has the old type, the second one the new.
        CHECK_THAT(prompt.run("(q, { x = 3; y = 4 })"),
                   ContainsSubstring("(named \"session:1\" \"P\")")
                       && ContainsSubstring("(named \"session:5\" \"P\")"));
        // An older function still says which type it takes.
        CHECK_THAT(prompt.run("dist { x = 3; y = 4 }"), ContainsSubstring("(record \"session:1\" \"P\""));
        prompt.define("type P = { z: i64 }");
        CHECK_THAT(prompt.run("(q, { x = 3; y = 4 })"), ContainsSubstring("no record type has"));
    }
    SECTION("two types in scope")
    {
        prompt.define("type Q = { x: i64; y: i64 }");
        CHECK_THAT(prompt.run("{ x = 3; y = 4 }"), ContainsSubstring("several record types have"));
    }
    SECTION("one in a module")
    {
        prompt.define("module Inner =\n  type R = { deep: i64 }");
        prompt.define("let r = { deep = 1 }");
        CHECK_THAT(prompt.run("r.deep"), ContainsSubstring("Prompt.show"));
    }
    SECTION("an interface holds only the records that it uses")
    {
        prompt.define("type S = { w: i64 }");
        prompt.define("type U = { p: P }");
        auto const records = prompt.scope.shownTypes().records;
        CHECK(records.at("session:5")->imports.empty());
        CHECK(records.at("session:6")->imports.size() == 1);
    }
}

TEST_CASE("PromptCheck: what is still used is not released", "[frontend][prompt][tree][scope]")
{
    SECTION("a value that a function uses")
    {
        auto prompt = PromptRunner {};
        prompt.define("let x = 1");
        prompt.define("let f () = x");
        prompt.define("let x = 2");
        CHECK(prompt.takeReleased().empty());
        prompt.define("let x = 3");
        CHECK(prompt.takeReleased() == "session:3.x");
    }
    SECTION("a function that a definition holds as a value")
    {
        auto prompt = PromptRunner {};
        prompt.define("let a = 5");
        prompt.define("let mk = fun x -> x + a");
        prompt.define("let g y = mk y");
        prompt.define("let mk = 1");
        prompt.define("let a = 1");
        CHECK(prompt.takeReleased().empty());
    }
    SECTION("a partial call")
    {
        auto prompt = PromptRunner {};
        prompt.define("let add x y = x + y");
        prompt.define("let mk = add 3");
        prompt.define("let g y = mk y");
        prompt.define("let add = 1");
        prompt.define("let mk = 1");
        CHECK(prompt.takeReleased().empty());
    }
    SECTION("a value that was only shown")
    {
        auto prompt = PromptRunner {};
        prompt.define("let t = 1");
        prompt.run("t");
        prompt.define("let t = 2");
        CHECK(prompt.takeReleased() == "session:1.t");
    }
}

TEST_CASE("PromptCheck: the values of variables are no patterns", "[frontend][prompt][tree][words]")
{
    // Only what is written can be a pattern. In front of one, what is computed is quoted.
    for (auto const* const line:
         { "echo $A", "echo \"$A\"", "echo $A/x", "rm $A/x", "echo a$?", "$EDITOR a.txt" })
    {
        CAPTURE(line);
        CHECK_THAT(shapeOfLine(line),
                   StartsWith("(main") && !ContainsSubstring("(pattern")
                       && !ContainsSubstring("Command.home"));
    }
    CHECK_THAT(shapeOfLine("echo $A/*.c"),
               ContainsSubstring("(pattern") && ContainsSubstring("(builtin \"Command.quote\")")
                   && ContainsSubstring("(string \"/*.c\")"));
    CHECK_THAT(shapeOfLine("kill $(pidof x)"), ContainsSubstring("Prompt.words"));

    // `$DIR/x` is computed as an operand, so it fails before a file is opened or a program is started.
    for (auto const* const line: { "echo a > f $DIR/x", "a | b $DIR/x" })
    {
        CAPTURE(line);
        CHECK_THAT(shapeOfLine(line),
                   ContainsSubstring("(callDirect (builtin \"Command.notEmpty\")")
                       && ContainsSubstring("exitWith function"));
    }
}

TEST_CASE("PromptCheck: values and outputs in a line are data for a built-in command",
          "[frontend][prompt][tree][words]")
{
    // Each word of what stands alone is data. So is one text that starts with something computed.
    constexpr auto Words = std::string_view { "(callDirect (builtin \"Command.dataWords\")" };
    constexpr auto Text = std::string_view { "(callDirect (builtin \"Command.data\")" };

    struct Row
    {
        std::string_view line;
        bool hasWords = false;
        bool hasText = false;
    };

    for (auto const& [line, hasWords, hasText]: std::to_array<Row>({
             { .line = "rm $(ls)", .hasWords = true },
             { .line = "rm $A", .hasWords = true },
             { .line = "rm $A &", .hasWords = true },
             { .line = "rm $A (f) $\"{1}\"", .hasWords = true, .hasText = true },
             { .line = "rm \"$A\"", .hasText = true },
             { .line = "rm $A/x", .hasText = true },
             { .line = "rm -$A" },
             { .line = "rm $A*" },
             { .line = "rm ...[\"-r\"]" },
             { .line = "git $A $(ls) \"$A\"" },
             { .line = "ll $A" },
         }))
    {
        CAPTURE(line);
        auto runner = PromptRunner {};
        runner.define("let ll ...args = & ls ...args");
        runner.define("let f = \"-rf\"");
        auto const tree = runner.run(line);
        CAPTURE(tree);
        CHECK(tree.contains("(command"));
        CHECK(tree.contains(Words) == hasWords);
        CHECK(tree.contains(Text) == hasText);
    }
}

TEST_CASE("PromptCheck: the input of a command and '>&2'", "[frontend][prompt][check][here]")
{
    if (endo::frontend::testing::hasNoHereDocuments())
        return;
    auto runner = PromptRunner {};
    auto const here = runner.run("cat <<EOF\nhello $NAME\nEOF");
    INFO(here);
    CHECK(here.contains("(input @1:5-1:10"));
    auto const redirected = runner.run("echo a >&2");
    INFO(redirected);
    CHECK(redirected.contains("(redirect outputToErrors"));
}

TEST_CASE("PromptCheck: a line sets and reads the properties of the shell", "[frontend][prompt][tree]")
{
    auto prompt = PromptRunner {};
    CHECK_THAT(shapeOfText(prompt.run("Prompt.spacing <- 1")), ContainsSubstring("(builtin \"Prompt.set\")"));
    auto const read = shapeOfText(prompt.run("Prompt.spacing"));
    CHECK_THAT(read, ContainsSubstring("(builtin \"Prompt.get\")"));
    CHECK_THAT(read, ContainsSubstring("(builtin \"Prompt.show\")"));
}

TEST_CASE("PromptCheck: a completer reads the properties of the shell, but cannot set them",
          "[frontend][prompt]")
{
    auto const check = [](std::string_view file, std::string_view source) {
        auto diagnostics = Diagnostics { std::string { file } };
        auto parsed = syntax::parse(std::string { source }, std::string { file }, diagnostics);
        REQUIRE(diagnostics.all().empty());
        auto const scope = PromptScope { Catalogue::builtIn() };
        auto const part = SessionPart { .session = "session:1" };
        return messages(
            checkPart(std::move(parsed), source, part, scope, Catalogue::builtIn(), {}).diagnostics);
    };
    constexpr auto Setting = std::string_view { "Prompt.spacing <- 1" };
    CHECK_THAT(check("/home/completers/gh.endo", Setting), ContainsSubstring("a completer cannot set"));
    CHECK(check("/home/completers/gh.endo", "println Prompt.spacing").empty());
    CHECK(check("/home/init.endo", Setting).empty());
}

TEST_CASE("PromptCheck: the text at a place, or at none")
{
    constexpr auto Source = std::string_view { "let a = 1\nprint a" };
    CHECK(textAt(Source, { .line = 2, .column = 7, .endLine = 2, .endColumn = 8 }) == "a");
    CHECK(textAt(Source, { .line = 1, .column = 5, .endLine = 2, .endColumn = 2 }).empty());
    // An internal error has no place.
    CHECK(textAt(Source, {}).empty());
    CHECK(textAt("", { .line = 1, .column = 1, .endLine = 1, .endColumn = 1 }).empty());
}
