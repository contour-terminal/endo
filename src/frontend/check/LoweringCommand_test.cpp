// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <filesystem>
#include <format>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/check/TestLowering.hpp>
#include <frontend/syntax/TestCorpus.hpp>

using namespace endo::frontend;
using namespace endo::frontend::testing;

namespace
{

/// @return The messages for a source that cannot be lowered, with their places.
[[nodiscard]] std::string mistakesIn(std::string_view source)
{
    auto const result = lowered(source);
    CHECK(result.isChecked);
    CHECK(!result.tree);
    auto text = std::string {};
    for (auto const& diagnostic: result.diagnostics)
        text += std::format("{}:{}-{}: {}\n",
                            diagnostic.range.line,
                            diagnostic.range.column,
                            diagnostic.range.endColumn,
                            diagnostic.message);
    return text;
}

/// Checks that the trees of some sources have the expected parts.
void checkParts(std::vector<Sample> const& samples)
{
    auto const missing = missingParts(samples);
    CAPTURE(missing);
    CHECK(missing.empty());
}

} // namespace

TEST_CASE("Lowering: the commands of the documentation")
{
    auto const folder = std::filesystem::path { ENDO_TYPED_TREES_DIR };
    for (auto const name: std::to_array<std::string_view>({ "add", "build", "recent", "upper", "version" }))
    {
        CAPTURE(name);
        auto const source = syntax::testing::readFile(folder / std::format("{}.endo", name));
        CHECK(treeOf(source, std::format("{}.endo", name))
              == syntax::testing::readFile(folder / std::format("{}.tree", name)));
    }
}

TEST_CASE("Lowering: the words of commands")
{
    checkParts({
        { .source = R"(let f () = & git "a b" a"b c" '' x)",
          .parts = { R"((command print (program (string "git") (string "a b") (string "ab c") (string "") (string "x"))))" } },
        { .source = R"(let f (y: str) = & git --x=$"{y}"z)",
          .parts = { R"((callDirect (builtin "concat") (typeArgs) (callDirect (builtin "concat") (typeArgs) (string "--x=") (local 0)) (string "z")))" } },
        // Texts that touch are joined, also with those of an interpolated string.
        { .source = R"(let f (y: i64) = & git a$"b{y}")",
          .parts = { R"((callDirect (builtin "concat") (typeArgs) (string "ab") (callDirect (builtin "toText") (typeArgs 0) (local 0))))" } },
        { .source = R"(let f (s: str) (n: i64) (b: bool) = & git (s) (n) (b))",
          .parts = { R"((string "git") (local 0) (callDirect (builtin "toText")",
                     R"((local 1)) (callDirect)" } },
        { .source = "let f (xs: list<str>) = & git ...xs ...([\"a\"])",
          .parts = { R"((program (string "git") (local 0) (list (string "a"))))" } },
        { .source = "let f () = & git ~ ~bob ~/x '~'",
          .parts = { R"((string "git") (callDirect (builtin "Command.home") (typeArgs) (string "")) (callDirect (builtin "Command.home") (typeArgs) (string "bob")) (callDirect (builtin "concat") (typeArgs) (callDirect (builtin "Command.home") (typeArgs) (string "")) (string "/x")) (string "~"))" } },
        // Which program runs depends only on how the name is written.
        { .source = "let f (d: str) = & $\"{d}/grep\" x | 'grep' x | grep x | ~/bin/a",
          .parts = {
              R"((program (callDirect (builtin "concat") (typeArgs) (local 0) (string "/grep")) (string "x")) (program (string "grep") (string "x")) (builtinCommand "grep" (string "x")) (program (callDirect (builtin "concat")",
          } },
    });
}

TEST_CASE("Lowering: a computed argument of a built-in command is data")
{
    checkParts({
        { .source = "let f (x: str) = & rm (x)",
          .parts = { R"((builtinCommand "rm" (callDirect (builtin "Command.data") (typeArgs) (local 0))))" } },
        // What is no text becomes one first.
        { .source = "let f (n: i64) = & rm (n)",
          .parts = { R"((builtinCommand "rm" (callDirect (builtin "Command.data") (typeArgs) (callDirect (builtin "toText") (typeArgs 0) (local 0)))))" } },
        { .source = "let f () = & rm (\"-rf\")",
          .parts = { R"((builtinCommand "rm" (callDirect (builtin "Command.data") (typeArgs) (string "-rf"))))" } },
        { .source = "let f (x: str) = & rm $\"{x}\" $\"{x}y\"",
          .parts = { R"((builtinCommand "rm" (callDirect (builtin "Command.data") (typeArgs) (local 0)) (callDirect (builtin "Command.data") (typeArgs) (callDirect (builtin "concat") (typeArgs) (local 0) (string "y")))))" } },
        { .source = "let f () = & rm ~/a",
          .parts = { R"((builtinCommand "rm" (callDirect (builtin "Command.data") (typeArgs) (callDirect (builtin "concat") (typeArgs) (callDirect (builtin "Command.home") (typeArgs) (string "")) (string "/a")))))" } },
        // Each word that braces make is one of its own, and the mark is no part of what is computed earlier.
        { .source = "let g (x: str) = x\nlet f (x: str) = & rm $\"{g x}\"{1,2} -$\"{x}\" (x)",
          .parts = { R"((builtinCommand "rm" (callDirect (builtin "Command.data") (typeArgs) (callDirect (builtin "concat") (typeArgs) (local 1) (string "1"))) (callDirect (builtin "Command.data") (typeArgs) (callDirect (builtin "concat") (typeArgs) (local 1) (string "2"))) (callDirect (builtin "concat") (typeArgs) (string "-") (local 0)) (callDirect (builtin "Command.data") (typeArgs) (local 0))))" } },
        { .source = "let g (x: str) = x\nlet f () = & rm (g \"1\") > $\"{g \"2\"}\" (g \"3\")",
          .parts = { R"((let 1 "" (callDirect (topLevel 0) (typeArgs) (string "1"))) (let 2 "" (callDirect (topLevel 0) (typeArgs) (string "2"))) (command print (builtinCommand "rm" (callDirect (builtin "Command.data") (typeArgs) (local 1)) (callDirect (builtin "Command.data") (typeArgs) (callDirect (topLevel 0) (typeArgs) (string "3"))) (redirect output (local 2)))))" } },
    });
    // Written words, lists, patterns, targets, inputs, and all that a program from outside gets.
    auto const plain = std::to_array<std::string_view>({
        "let f () = & rm -r a",
        "let f () = & rm \"-r\" '' {-,a}",
        "let f (x: str) = & rm $\"-{x}\" -$\"{x}\"",
        "let f (xs: list<str>) = & rm ...xs",
        "let f (x: str) = & rm *$\"{x}\" $\"{x}\"* ~/*",
        "let f (x: str) = & rm a > (x)",
        "let f (x: str) = (& cat | (fun _ -> x) | cat)",
        "let f (x: str) = & git log (x) $\"{x}\" ~/a",
        "let f (x: str) = & 'rm' (x)",
        "let f (x: str) = & { A = x } rm a",
    });
    for (auto const source: plain)
    {
        CAPTURE(source);
        auto const result = lowered(source);
        CAPTURE(messages(result.diagnostics));
        REQUIRE(result.tree);
        CHECK_FALSE(treeOf(source).contains("Command.data"));
    }
}

TEST_CASE("Lowering: the variables of a command are texts")
{
    checkParts({
        { .source = "let f (n: i64) (b: bool) (s: str) = & { A = n; B = b; C = s } git",
          .parts = { R"((set "A" (callDirect (builtin "toText") (typeArgs 0) (local 0))))",
                     R"((set "B" (callDirect (builtin "toText")",
                     R"((set "C" (local 2)))" } },
        // Both commands get the same text.
        { .source = "let f (n: i64) = & { A = n } git | (fun s -> s) | git",
          .parts = { R"((let 1 "" (callDirect (builtin "toText") (typeArgs 0) (local 0))))",
                     R"((set "A" (local 1)))" } },
        { .source = "let f () = & set-user-var NAME value",
          .parts = { R"((builtinCommand "set-user-var" (string "NAME") (string "value")))" } },
    });
}

TEST_CASE("Lowering: patterns for the names of files")
{
    checkParts({
        { .source = "let f () = & git *.cpp src/**/[!ab]?",
          .parts = { R"((pattern (string "*.cpp")) (pattern (string "src/**/[!ab]?")))" } },
        // For the tree, only '!' excludes characters.
        { .source = "let f () = & git [^ab]*", .parts = { R"((pattern (string "[!ab]*")))" } },
        // A ']' at the start belongs to the set.
        { .source = "let f () = & git []x] [!]x]* [^]x]*",
          .parts = { R"((pattern (string "[]x]")) (pattern (string "[!]x]*")) (pattern (string "[!]x]*")))" } },
        { .source = R"(let f () = & git "a*[b]?\\"/*.c '*')",
          .parts = { R"((pattern (string "a\\*\\[b\\]\\?\\\\/*.c")) (string "*"))" } },
        { .source = R"(let f (d: str) = & git $"{d}"/*.c)",
          .parts = { R"((pattern (callDirect (builtin "concat") (typeArgs) (callDirect (builtin "Command.quote") (typeArgs) (local 0)) (string "/*.c"))))" } },
        { .source = "let f () = & git ~/*.c",
          .parts = { R"((pattern (callDirect (builtin "concat") (typeArgs) (callDirect (builtin "Command.quote") (typeArgs) (callDirect (builtin "Command.home") (typeArgs) (string ""))) (string "/*.c"))))" } },
        // A bracket that is only a character cannot start a set together with what follows.
        { .source = "let f () = & git []x*", .parts = { R"((pattern (string "\\[]x*")))" } },
        // A separator of Windows does not quote what follows it.
        { .source = R"(let f () = & git C:\"*a"*)", .parts = { R"((pattern (string "C:\\\\\\*a*")))" } },
        { .source = R"(let f () = & git C:\src\*.c)", .parts = { R"((pattern (string "C:\\src\\*.c")))" } },
    });
}

TEST_CASE("Lowering: braces make several words")
{
    checkParts({
        { .source = "let f () = & git f{1,2} *.{c,h}",
          .parts = { R"((string "f1") (string "f2") (pattern (string "*.c")) (pattern (string "*.h")))" } },
        { .source = "let f () = & git {a,*}x '{a,b}' {} {a}",
          .parts = { R"((string "ax") (pattern (string "*x")) (string "{a,b}") (string "{}") (string "{a}"))" } },
        { .source = "let f () = & git {a,b}{1..2}",
          .parts = { R"((string "a1") (string "a2") (string "b1") (string "b2"))" } },
        // The value of a name can be used twice.
        { .source = R"(let f (d: str) = & git $"{d}"{1,2})",
          .parts = { R"((command print (program (string "git") (callDirect (builtin "concat") (typeArgs) (local 0) (string "1")) (callDirect (builtin "concat") (typeArgs) (local 0) (string "2")))))" } },
        // All else that is computed keeps its place before or behind the value.
        { .source = R"(let g (x: str) = x
let f (d: str) = & { A = g "v" } git (g "1") $"{g d}"{1,2} k (g "2") > $"{g d}")",
          .parts = { R"((block (cleanup) (let 1 "" (callDirect (topLevel 0) (typeArgs) (string "v"))) (let 2 "" (callDirect (topLevel 0) (typeArgs) (string "1"))) (let 3 "" (callDirect (topLevel 0) (typeArgs) (local 0))) (let 4 "" (callDirect (topLevel 0) (typeArgs) (string "2"))) (let 5 "" (callDirect (topLevel 0) (typeArgs) (local 0))) (command print (set "A" (local 1)) (program (string "git") (local 2) (callDirect (builtin "concat") (typeArgs) (local 3) (string "1")) (callDirect (builtin "concat") (typeArgs) (local 3) (string "2")) (string "k") (local 4) (redirect output (local 5)))))" } },
        // The home directory is looked up once.
        { .source = "let f () = & git ~/{a,b}",
          .parts = { R"((block (cleanup) (let 1 "" (callDirect (builtin "Command.home") (typeArgs) (string ""))) (command)",
                     R"((local 1) (string "/a"))",
                     R"((local 1) (string "/b"))" } },
        // One word needs no name for its value.
        { .source = R"(let g (x: str) = x
let f () = & git $"{g "a"}"{1..1})",
          .parts = { R"((command print (program (string "git") (callDirect (builtin "concat") (typeArgs) (callDirect (topLevel 0))" } },
    });
}

TEST_CASE("Lowering: braces with a mistake")
{
    CHECK(mistakesIn("let f () = & git ab{1..x}").starts_with("1:20-26: "));
    CHECK(mistakesIn("let f () = & git {x,ä{a..bc}}").starts_with("1:22-29: "));
    CHECK(mistakesIn("let f () = & git {1..3..1}").starts_with("1:18-27: "));
    CHECK(mistakesIn("let f () = & git {1..10001} x").starts_with("1:18-28: "));
    CHECK(mistakesIn("let f () = & git x{1..101}{1..100}y").starts_with("1:18-36: "));
    CHECK(mistakesIn("let f () = & git {-9223372036854775808..9223372036854775807}").contains("10,000"));
    // Each is reported once, also if nothing uses the function, or if there are several copies of it.
    auto const twice = mistakesIn("let f (y: str) =\n    let g x = (& git {1..x} | (fun _ -> y))\n    1\n"
                                  "& git {a..1}");
    CHECK(std::ranges::count(twice, '\n') == 2);
    CHECK(twice.contains("2:22-28: "));
    CHECK(twice.contains("4:7-13: "));
}

TEST_CASE("Lowering: classes of characters do not exist in commands")
{
    CHECK(mistakesIn("let f () = & git *[[:alpha:]]x").starts_with("1:19-30: "));
    CHECK(mistakesIn("let f () = & git [^_[:digit:]]").starts_with("1:18-31: "));
    CHECK(mistakesIn("let f () = & git {a,b[[:alpha:]]}").starts_with("1:22-33: "));
    checkParts({ { .source = "let f () = & git [:a]*", .parts = { R"((pattern (string "[:a]*")))" } } });
}

TEST_CASE("Lowering: redirects")
{
    checkParts({
        { .source = "let f () = & git < a >> b 2>> c 2> d",
          .parts = { R"((redirect input (string "a")) (redirect appendOutput (string "b")) (redirect appendErrors (string "c")) (redirect errors (string "d")))" } },
        { .source = "let f () = & git &> a | git &>> b",
          .parts = { R"((redirect output (string "a")) (redirect errorsToOutput))",
                     R"((redirect appendOutput (string "b")) (redirect errorsToOutput))" } },
        // They stand behind the arguments, but are computed where they are written.
        { .source = "let f () = & git > a b",
          .parts = { R"((program (string "git") (string "b") (redirect output (string "a"))))" } },
        { .source = R"(let g (x: str) = x
let f () = & git (g "1") > $"{g "2"}" (g "3"))",
          .parts = { R"((block (cleanup) (let 1 "" (callDirect (topLevel 0) (typeArgs) (string "1"))) (let 2 "" (callDirect (topLevel 0) (typeArgs) (string "2"))) (command print (program (string "git") (local 1) (callDirect (topLevel 0) (typeArgs) (string "3")) (redirect output (local 2)))))" } },
    });
    // Both redirects have the place of the one in the source.
    auto const both = treeOf("let f () = & git &> a");
    CHECK(both.contains("(redirect output @1:18-1:22"));
    CHECK(both.contains("(redirect errorsToOutput @1:18-1:22)"));
}

TEST_CASE("Lowering: functions between commands")
{
    checkParts({
        { .source = "let f () = (& git a | (toUpper) | git b)",
          .parts = { R"((match (command capture (program (string "git") (string "a"))) (arm (case "Ok" (bind 1 "")) (command capture (input (callDirect (builtin "Command.endLine") (typeArgs) (callDirect (builtin "toUpper") (typeArgs) (local 1)))) (program (string "git") (string "b")))) (arm (case "Error" (bind 2 "")) (case "Error" (local 2))))" } },
        // At the end: what it gives is captured, printed, or nothing.
        { .source = "let f () = (& git a | (fun _ -> 1))",
          .parts = { R"((case "Ok" (callIndirect (lambda)" } },
        { .source = "let f () = & git a | (toUpper)",
          .parts = { R"((case "Ok" (callDirect (builtin "print") (typeArgs 4) (callDirect (builtin "Command.endLine") (typeArgs) (callDirect (builtin "toUpper") (typeArgs) (local 1)))))" } },
        { .source = "let f () = & git a | (println)",
          .parts = { R"((case "Ok" (callDirect (builtin "println") (typeArgs 4) (local 1))))" } },
        // Two functions next to each other.
        { .source = "let f () = (& git a | (toUpper) | (lines))",
          .parts = { R"((callDirect (builtin "lines") (typeArgs) (callDirect (builtin "toUpper") (typeArgs) (local 1))))" } },
        // The function is computed when its turn comes.
        { .source = "let g (n: i64) = fun (s: str) -> s\nlet f () = (& git a | (g 1))",
          .parts = { R"((arm (case "Ok" (bind 1 "")) (case "Ok" (callIndirect (callDirect (topLevel 0) (typeArgs) (int 1)) (local 1))))" } },
        { .source = "let same x = x\nlet f () = (& git a | (same) | git b)",
          .parts = { R"((callDirect (topLevel 0) (typeArgs 3) (local 1)))" } },
        // Variables are computed once, before anything starts, and all commands get them.
        { .source = "let g (x: str) = x\nlet f () = (& { A = g \"1\"; B = \"2\" } git a | (toUpper) | git b)",
          .parts = { R"((block (cleanup) (let 1 "" (callDirect (topLevel 0) (typeArgs) (string "1"))) (match (command capture (set "A" (local 1)) (set "B" (string "2")) (program)",
                     R"((command capture (set "A" (local 1)) (set "B" (string "2")) (input)" } },
        // What stands behind the function is computed behind it.
        { .source = "let g (x: str) = x\nlet f () = (& git a | (g) | git {1,2}$\"{g \"b\"}\")",
          .parts = { R"((block (cleanup) (let 2 "" (callDirect (builtin "Command.endLine") (typeArgs) (callDirect (topLevel 0) (typeArgs) (local 1)))) (let 3 "" (callDirect (topLevel 0) (typeArgs) (string "b"))) (command capture (input (local 2)))" } },
    });
}

TEST_CASE("Lowering: where the error of a command goes")
{
    checkParts({
        { .source = "let f (): result<i64, Error> =\n    & git a\n    Ok 1",
          .parts = { R"((block (cleanup) (match (command print (program (string "git") (string "a"))) (arm (case "Ok" (bind 1 "")) (local 1)) (arm (case "Error" (bind 2 "")) (exitWith function (case "Error" (local 2))))) (case "Ok" (int 1))))" } },
        { .source = "let f () =\n    try\n        & git a\n        1\n    with\n    | Error _ -> 2",
          .parts = { "(exitWith (try 0) (case \"Error\"" } },
        { .source =
              "let f (): result<unit, Error> =\n    try\n        & git a\n    with\n    | Error _ ->\n       "
              " & git b\n    Ok ()",
          .parts = { "(exitWith (try 0) (case \"Error\"", "(exitWith function (case \"Error\"" } },
        { .source = "if true then\n    & git a",
          .parts = { "(main (notChecked) (cleanup) (if (bool true) (match (command print" } },
        { .source = "& git a | (toUpper) | sort",
          .parts = { R"((main (notChecked) (cleanup) (match (match (command capture)",
                     "(exitWith function" } },
        { .source = "let g (h: unit -> result<unit, Error>) = h\nlet r = g (fun () -> & git a)",
          .parts = { "(lambda (params (0 \"\" 0)) (captures) (notChecked) (command print" } },
    });
}

TEST_CASE("Lowering: programs with commands have valid trees")
{
    auto const samples = std::to_array<std::string_view>({
        "let f (x: 'a) =\n    let g y = (& git $\"{y}\"{1,2} | (fun s -> (s, y)))\n    (g 1, g \"a\")",
        "let mut dir = \"a\"\n& git (dir) $\"{dir}\"{1,2}/* > $\"{dir}\" (dir)",
        "for i in 1..3 do\n    & git (i) | (toUpper) | (print)",
        "match (& grep -q TODO x) with\n| Ok _ -> println \"yes\"\n| Error e -> println e.message",
        "let use file = (File.open \"a\" \"r\")?\n& git a",
        "& cat {1..10000}",
        "& echo a | cat\n& echo b",
    });
    for (auto const source: samples)
    {
        CAPTURE(source);
        auto const result = lowered(source);
        CAPTURE(messages(result.diagnostics));
        REQUIRE(result.tree);
        auto const mistakes = mistakesOf(*result.tree);
        CAPTURE(mistakes);
        CHECK(mistakes.empty());
    }
}
