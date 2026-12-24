// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <array>
#include <map>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>

#include <frontend/catalogue/BuiltinCommands.hpp>
#include <frontend/check/TestInference.hpp>

using namespace endo::frontend;
using namespace endo::frontend::testing;
using Catch::Generators::from_range;

namespace
{

/// A source, and the type of its last definition or everything that is reported.
struct Sample
{
    std::string_view source;
    std::string_view expected;
};

constexpr auto TypeSamples = std::to_array<Sample>({
    // Captured
    { .source = "let x = (& git describe)", .expected = "result<str, Error>" },
    { .source = "let x = & git describe", .expected = "result<str, Error>" },
    { .source = "let x = (& git describe)?", .expected = "str" },
    { .source = "let f () = (& git describe)", .expected = "unit -> result<str, Error>" },
    { .source = "let f () =\n    let x = & git describe\n    x", .expected = "unit -> result<str, Error>" },
    { .source = "let x = (& cat a.txt | (lines))", .expected = "result<list<str>, Error>" },
    { .source = "let x = (& cat a.txt | (fun t -> byte_length t))", .expected = "result<i64, Error>" },
    { .source = "let x = (& cat a.txt | (toUpper) | sort | (lines))?", .expected = "list<str>" },
    { .source = "let x = & cat a.txt |> ignore", .expected = "unit" },
    { .source = "let x = [(& a); (& b)]", .expected = "list<result<str, Error>>" },
    { .source = "let x =\n    if true then & a\n    else & b", .expected = "result<str, Error>" },
    { .source = "let x =\n    try & a\n    with | Error e -> e.message", .expected = "str" },
    { .source = "let f () = (if true then { & a } else & b)", .expected = "unit -> result<str, Error>" },

    // The last line of a function
    { .source = "let f () = & git log | head -n 5", .expected = "unit -> result<unit, Error>" },
    { .source = "let f (): result<unit, Error> = & git log", .expected = "unit -> result<unit, Error>" },
    { .source = "let f = fun () -> & git log", .expected = "unit -> result<unit, Error>" },
    { .source = "let f () =\n    println 1\n    & git log", .expected = "unit -> result<unit, Error>" },
    { .source = "let f b =\n    if b then & a\n    else & b", .expected = "bool -> result<unit, Error>" },
    { .source = "let f o =\n    match o with\n    | Some x -> & rm (x + \"a\")\n    | None -> Ok ()",
      .expected = "option<str> -> result<unit, Error>" },
    { .source = "let f () =\n    try & a\n    finally println 1", .expected = "unit -> result<unit, Error>" },
    { .source = "let f () = & cat a.txt | (print)", .expected = "unit -> result<unit, Error>" },
    { .source = "let f () = & cat a.txt | (toUpper)", .expected = "unit -> result<unit, Error>" },
    { .source = "let ll ...args = & exa -l ...args", .expected = "list<str> -> result<unit, Error>" },
    { .source = "module M =\n    let width with get () = & a\nlet x = M.width",
      .expected = "result<unit, Error>" },

    // Statements
    { .source = "let f () =\n    & git fetch\n    & git log", .expected = "unit -> result<unit, Error>" },
    { .source = "let f () =\n    & git fetch\n    Ok 1", .expected = "unit -> result<i64, Error>" },
    { .source = "let f b =\n    if b then & git fetch\n    Ok 1", .expected = "bool -> result<i64, Error>" },
    { .source = "let f b =\n    if b then & git fetch\n    else println 1\n    Ok 1",
      .expected = "bool -> result<i64, Error>" },
    { .source = "let f xs =\n    for x in xs do & rm (x + \"\")\n    Ok ()",
      .expected = "list<str> -> result<unit, Error>" },
    { .source = "let f b =\n    while b do & git fetch\n    Ok ()",
      .expected = "bool -> result<unit, Error>" },
    { .source = "let f () =\n    try\n        & git fetch\n        1\n    with\n    | Error e -> e.code",
      .expected = "unit -> i64" },
    { .source = "let f () =\n    try & git fetch\n    with\n    | Error e -> println e.message",
      .expected = "unit -> unit" },
    { .source = "& git fetch\nif true then & git log\nlet x = 1", .expected = "i64" },
    { .source = "& cat a.txt | (println)\n& cat a.txt | (toUpper)\nlet x = 1", .expected = "i64" },

    // Words
    { .source = "let f (a: str) (b: bool) (c: u8) (d: f64) = & a (a) (b) (c) (d) (5)",
      .expected = "str -> bool -> u8 -> f64 -> result<unit, Error>" },
    { .source = "type Port = i64 where self >= 1\nlet f (p: Port) = & nc host (p)",
      .expected = "Port -> result<unit, Error>" },
    { .source = R"(let f d = & a --x=$"{d + "/"}" "b"/*.c ~ f{1,2} > (d) < $"{d}/x" 2>&1)",
      .expected = "str -> result<unit, Error>" },
    { .source = "let f d = & { LANG = \"C\"; DIR = d } make", .expected = "str -> result<unit, Error>" },
    { .source = "let f (d: str) = & $\"{d}/tool\" x", .expected = "str -> result<unit, Error>" },

    // A 'try' whose body ends in a command gives nothing, and so do its arms.
    { .source = "let f () =\n    try & a\n    with\n    | Error _ -> & b\n    Ok ()",
      .expected = "unit -> result<unit, Error>" },
    { .source = "let f c =\n    try\n        if c then & a\n        else & b\n    with\n    | Error _ -> & "
                "b\n    Ok ()",
      .expected = "bool -> result<unit, Error>" },
    { .source = "let f () =\n    try\n        & a\n        Ok ()\n    with\n    | Error _ -> & b\n    Ok ()",
      .expected = "unit -> result<unit, Error>" },
    { .source = "let f () =\n    try println 1\n    finally\n        try & a\n        with\n        | Error "
                "_ -> ()",
      .expected = "unit -> unit" },

    // Functions in a pipeline whose result is open or has a condition
    { .source = "let f () = & a | (fun _ -> exit 1)", .expected = "unit -> result<unit, Error>" },
    { .source = "let f g = & a | (g)", .expected = "(str -> unit) -> result<unit, Error>" },
    { .source = "let f g = (& a | (g) | sort)", .expected = "(str -> str) -> result<str, Error>" },
    { .source = "type Name = str where self != \"\"\nlet f (g: str -> Name) = (& a | (g) | sort)",
      .expected = "(str -> Name) -> result<str, Error>" },
    { .source = "type Name = str where self != \"\"\nlet f (g: str -> Name) = & a | (g)",
      .expected = "(str -> Name) -> result<unit, Error>" },

    // Built-in commands
    { .source = "let f () =\n    & cd /tmp\n    & \"exit\" 1", .expected = "unit -> result<unit, Error>" },
    { .source = "let f () = & a exit cd", .expected = "unit -> result<unit, Error>" },
    { .source = "let x = (& read)?", .expected = "str" },
    { .source = "let x = (& read -r -p \"Name: \" -t 5)?", .expected = "str" },
    // An option can be in quotes.
    { .source = "let x = (& read \"-r\")?", .expected = "str" },
    { .source = R"(let x = (& read "-p" "Name: ")?)", .expected = "str" },
    { .source = "let x = (& read '-p' 'Name: ')?", .expected = "str" },
    { .source = "let x = & { A = \"1\" } timeout 5 a", .expected = "result<str, Error>" },
    { .source = "let x = & { A = \"1\" } cat f | a", .expected = "result<str, Error>" },

    // Later than the place around them
    { .source = "let x = lazy (fun () -> & a)", .expected = "lazy<unit -> result<unit, Error>>" },
    { .source = "let f () =\n    try println 1\n    finally (& rm x) |> ignore", .expected = "unit -> unit" },
});

constexpr auto ErrorSamples = std::to_array<Sample>({
    // The type of a function that ends in a command, or has one as a statement
    { .source = "let f (): unit = & a",
      .expected =
          "1:18 a command that ends a function gives result<unit, Error>, but unit is needed -> let the "
          "function give result<unit, Error>, or put the command in parentheses and use 'match'\n" },
    { .source = "let f (): result<str, Error> = & a",
      .expected = "1:32 a command that ends a function gives result<unit, Error>, but result<str, Error> is "
                  "needed -> put the command in parentheses to get what it prints\n" },
    { .source = "let f (): str = & a",
      .expected =
          "1:17 a command that ends a function gives result<unit, Error>, but str is needed -> let the "
          "function give result<unit, Error>, or put the command in parentheses and use 'match'\n" },
    { .source = "[\"a\"] |> each (fun x -> & a (x))",
      .expected =
          "1:25 a command that ends a function gives result<unit, Error>, but unit is needed -> put the "
          "command in parentheses and use 'match'\n" },
    { .source = "[\"a\"] |> each (fun x ->\n    & a (x)\n    println 1)",
      .expected = "2:5 a failing command passes an error of the type Error on, but the function gives unit "
                  "-> put the "
                  "command in parentheses and use 'match'\n" },
    { .source = "type E = { c: i64 }\nlet f (): result<i64, E> =\n    & a\n    Ok 1",
      .expected =
          "3:5 a failing command passes an error of the type Error on, but the function gives result<i64, E> "
          "-> put the command in parentheses and use 'match'\n" },
    { .source = "type E = { c: i64 }\nlet f (): result<unit, E> = & a",
      .expected = "2:29 a command that ends a function gives result<unit, Error>, but result<unit, E> is "
                  "needed -> put "
                  "the command in parentheses and use 'match'\n" },
    { .source = "let v with get () = \"a\" and set v = & a (v)",
      .expected = "1:37 a command that ends a function gives result<unit, Error>, but unit is needed -> put "
                  "the command in "
                  "parentheses and use 'match'\n" },
    { .source = "let v with get () = \"a\" and set v =\n    & a (v)\n    println v",
      .expected = "2:5 a failing command passes an error of the type Error on, but the function gives unit "
                  "-> put the "
                  "command in parentheses and use 'match'\n" },

    // A 'try' at the end of a function
    { .source = "let f () =\n    try & a\n    with\n    | Error _ -> & b",
      .expected = "2:5 expected result<'a, Error>, got unit -> write Ok () behind the whole 'try', on a line "
                  "of its own\n" },
    { .source = "let f (): result<unit, Error> =\n    try & a\n    with\n    | Error _ -> & b",
      .expected = "2:5 expected result<unit, Error>, got unit -> write Ok () behind the whole 'try', on a "
                  "line of its own\n" },
    { .source = "let f (): result<unit, Error> =\n    try & a\n    with\n    | Error _ -> println 1",
      .expected = "2:5 expected result<unit, Error>, got unit -> write Ok () behind the whole 'try', on a "
                  "line of its own\n" },
    { .source = "let f () =\n    try & a\n    with\n    | Error _ -> Ok ()",
      .expected =
          "4:18 the branches have different types: unit and result<unit, 'a> -> write Ok () behind the whole "
          "'try', on a line of its own\n" },
    { .source = "let f () =\n    try\n        & a\n        Ok ()\n    with\n    | Error _ -> & b",
      .expected =
          "6:18 the branches have different types: unit and result<unit, Error> -> write Ok () behind the "
          "whole 'try', on a line of its own\n" },

    // Built-in commands
    { .source = "& read \"name\"",
      .expected = "1:8 'read' does not set a variable in files -> write 'let name = (& read)?'\n" },
    { .source = "let f (): unit =\n    & a\n    println 1",
      .expected =
          "2:5 a failing command passes an error of the type Error on, but the function gives unit -> "
          "let the function give a result, or put the command in parentheses and use 'match'\n" },
    { .source = "let f (): option<i64> =\n    & a\n    None",
      .expected = "2:5 a failing command passes an error of the type Error on, but the function gives "
                  "option<i64> -> let the function give a result, or put the command in parentheses and use "
                  "'match'\n" },
    { .source = "let f () =\n    & a\n    println 1",
      .expected =
          "3:5 expected result<'a, Error>, got unit -> write Ok () behind it, on a line of its own\n" },
    { .source = "let f b =\n    if b then & a\n    else println 1",
      .expected =
          "3:10 the branches have different types: result<unit, Error> and unit -> write Ok () in the "
          "one that gives no result, on a line behind the rest\n" },

    // Places without a command
    { .source = "let s = seq {\n    & a\n    yield 1\n}",
      .expected = "2:5 a command cannot run in a 'seq' -> run it in a function\n" },
    { .source = "let s = lazy (& a)",
      .expected = "1:15 a command cannot run in a 'lazy' -> run it in a function\n" },
    { .source = "let s = lazy (try (& a) with | Error e -> \"\")",
      .expected = "1:20 a command cannot run in a 'lazy' -> run it in a function\n" },
    { .source = "let f () =\n    try println 1\n    finally & rm x",
      .expected =
          "3:13 nothing handles a failing command in a 'finally' part -> put the command in parentheses "
          "and use 'match'\n" },

    // Functions as stages
    { .source = "let x = (& a | (lines) | sort)",
      .expected =
          "1:17 the next command reads str, but this function gives list<str> -> put it last, or let it "
          "give a text\n" },
    { .source = "let f () = & a | (lines)",
      .expected =
          "1:19 this function gives list<str>, which is not printed -> put the command in parentheses "
          "to get the value, or let the function give a text\n" },
    { .source = "& a | (byte_length)",
      .expected = "1:8 this function gives i64, which is not printed -> put the command in parentheses "
                  "to get the value, or let the function give a text\n" },
    { .source = "let x = (& a | (fun (n: i64) -> n))",
      .expected = "1:17 expected str -> 'a, got i64 -> i64\n" },
    { .source = "let x = (& a | (5))", .expected = "1:17 expected str -> 'a, got i64\n" },

    // Words
    { .source = "let f x = & a (x)",
      .expected = "1:15 the type of this is not known -> add a type annotation, as in (x: str)\n" },
    { .source = "let f (x: option<str>) = & a (x)",
      .expected = "1:30 an argument must be a text, a truth value or a number, got option<str> -> convert it "
                  "with 'toText'\n" },
    { .source = "let f (x: list<str>) = & a (x)",
      .expected =
          "1:28 an argument must be a text, a truth value or a number, got list<str> -> write ...x to "
          "pass each element\n" },
    { .source = "let f (x: list<str>) = & a (tail x)",
      .expected = "1:28 an argument must be a text, a truth value or a number, got list<str> -> write "
                  "...(list) to pass each element\n" },
    { .source = "& a (println)",
      .expected = "1:5 an argument must be a text, a truth value or a number, got 'a -> unit\n" },
    { .source = "let f (x: list<i64>) = & a ...x",
      .expected = "1:31 expected list<str>, got list<i64> -> convert the elements with 'map toText'\n" },
    { .source = "let f (x: str) = & a ...x", .expected = "1:25 expected list<str>, got str\n" },
    { .source = "& { A = 1; B = true; C = 2.5; D = \"x\" } a", .expected = "" },
    { .source = "let f (b: bool) (n: u8): result<unit, Error> = & { A = b; B = n } a", .expected = "" },
    { .source = "& { A = [1] } a",
      .expected = "1:9 the value of a variable must be a text, a truth value or a number, got list<i64> -> "
                  "convert it with 'toText'\n" },
    { .source = "& set-user-var NAME value", .expected = "" },
    { .source = "& a > (5)", .expected = "1:8 expected str, got i64 -> convert it with 'toText'\n" },
    { .source = "& a > *.txt",
      .expected =
          "1:7 '*' does not stand for a file here -> write the name of one file, or put it in quotes\n" },
    { .source = "& a < x{1,2}",
      .expected = "1:8 '{1,2}' does not stand for a file here -> write the name of one file, or put it in "
                  "quotes\n" },

    // One mistake is one error, whatever is around the command
    { .source = "let f (): unit =\n    & exit 1\n    println 1",
      .expected = "2:7 'exit' is only available at the prompt -> write 'exit' without '&'\n" },
    { .source = "let f (): str = & a > *.c",
      .expected =
          "1:23 '*' does not stand for a file here -> write the name of one file, or put it in quotes\n" },
    { .source = "try & a (println)\nwith | Error e -> println e.message",
      .expected = "1:9 an argument must be a text, a truth value or a number, got 'a -> unit\n" },

    // Built-in commands that change the process
    { .source = "& exit 1",
      .expected = "1:3 'exit' is only available at the prompt -> write 'exit' without '&'\n" },
    { .source = "& export A=1",
      .expected = "1:3 'export' is only available at the prompt -> write 'let export NAME = value'\n" },
    { .source = "& set A 1",
      .expected = "1:3 'set' is only available at the prompt -> write 'let export NAME = "
                  "value'\n" },
    { .source = "& unset A",
      .expected = "1:3 'unset' is only available at the prompt -> leave the variable out of a command: "
                  "& env -u NAME cmd\n" },
    { .source = "& source x.endo",
      .expected = "1:3 'source' is only available at the prompt, in init.endo and in a file that 'source' "
                  "runs -> write 'import' to use another file\n" },
    { .source = "& bind ctrl+t transpose",
      .expected = "1:3 'bind' is only available at the prompt -> write (Shell.bind \"ctrl+t\" "
                  "\"transpose\")? in init.endo\n" },
    { .source = "& bind -r ctrl+t",
      .expected = "1:3 'bind' is only available at the prompt -> write (Shell.unbind \"ctrl+t\")? in "
                  "init.endo\n" },
    { .source = "& bind --reset",
      .expected = "1:3 'bind' is only available at the prompt -> write (Shell.resetBindings ())? in "
                  "init.endo\n" },
    { .source = "& bind --list",
      .expected = "1:3 'bind' is only available at the prompt -> files can only change bindings, with "
                  "Shell.bind and Shell.unbind in init.endo\n" },
    { .source = "& source-env a.sh",
      .expected = "1:3 'source-env' is only available at the prompt -> write (Shell.loadEnvironment "
                  "\"script.sh\" [])? in init.endo\n" },
    { .source = "& a | history", .expected = "1:7 'history' is only available at the prompt\n" },
    { .source = "& jobs",
      .expected = "1:3 'jobs' is only available at the prompt, since files have no jobs\n" },
    { .source = "& wait",
      .expected = "1:3 'wait' is only available at the prompt, since files have no jobs\n" },
    { .source = "& cd /tmp | cat",
      .expected = "1:3 'cd' must be the only command of its pipeline -> write it on a line of its own\n" },
    { .source = "& cat a | cd /tmp | cd /",
      .expected = "1:11 'cd' must be the only command of its pipeline -> write it on a line of its own\n" },
    { .source = "& cd /tmp | (println)",
      .expected = "1:3 'cd' must be the only command of its pipeline -> write it on a line of its own\n" },
    { .source = "& cd /tmp /foo",
      .expected = "1:11 'cd' takes only one directory -> if its name has spaces, put it in quotes\n" },
    { .source = "& cd my dir name",
      .expected = "1:9 'cd' takes only one directory -> if its name has spaces, put it in quotes\n" },
    { .source = "let cdr (args: list<str>) = & cd /tmp ...args",
      .expected = "1:39 'cd' takes one directory, not a list -> write the directory: & cd (dir)\n" },
    { .source = "& cd /tmp > /tmp/out.txt",
      .expected = "1:11 'cd' reads and prints nothing, so it cannot have a redirect -> remove it\n" },
    { .source = "& cd /tmp 2>&1",
      .expected = "1:11 'cd' reads and prints nothing, so it cannot have a redirect -> remove it\n" },
    { .source = "& cd\n& cd ~\n& cd -\n& \"cd\" a b", .expected = "" },
    { .source = "& read name",
      .expected = "1:8 'read' does not set a variable in files -> write 'let name = (& read)?'\n" },
    { .source = "& read -r -p \"Name\" name other",
      .expected = "1:21 'read' does not set a variable in files -> write 'let name = (& read)?'\n" },
    { .source = "& { A = \"1\" } cat f | sort",
      .expected = "1:5 no command here can see 'A', since all are built in -> remove it, or run an external "
                  "program\n" },
});

/// @return What is reported for a source in a file of some kind.
[[nodiscard]] std::string errorsAs(endo::typedtree::FileKind kind, std::string_view source)
{
    auto names = resolved(source);
    names.file.kind = kind;
    auto diagnostics = Diagnostics { "t.endo" };
    std::ignore = infer(std::move(names.file), Catalogue::builtIn(), {}, diagnostics);
    return messages({ std::from_range, diagnostics.all() });
}

} // namespace

TEST_CASE("Types of commands")
{
    auto const& sample = GENERATE(from_range(TypeSamples));
    CAPTURE(sample.source);
    CHECK(lastType(sample.source) == sample.expected);
}

TEST_CASE("Mistakes in commands")
{
    auto const& sample = GENERATE(from_range(ErrorSamples));
    CAPTURE(sample.source);
    CHECK(typeErrorsIn(sample.source) == sample.expected);
}

TEST_CASE("Every built-in command for the prompt only is an error in files")
{
    for (auto const& command: BuiltinCommands)
    {
        CAPTURE(command.name);
        auto const isReported = typeErrorsIn(std::string { "& " }.append(command.name))
                                    .contains("is only available at the prompt");
        CHECK(isReported == (command.use == CommandUse::PromptOnly));
    }
}

TEST_CASE("Commands at the top level run in scripts and session files, not in modules")
{
    using enum endo::typedtree::FileKind;
    constexpr auto InModule = std::string_view {
        " a command cannot run in a module, outside of functions -> run it in a function\n"
    };
    CHECK(errorsAs(Script, "& a").empty());
    CHECK(errorsAs(Session, "& a").empty());
    CHECK(errorsAs(Module, "& a") == "1:1" + std::string { InModule });
    CHECK(errorsAs(Module, "let x: result<str, Error> = (& a)") == "1:30" + std::string { InModule });
    CHECK(errorsAs(Module, "let f (): result<unit, Error> = & a").empty());
}

TEST_CASE("Each command has its place")
{
    using enum CommandPlace;
    constexpr auto Source =
        std::string_view { "& a\nlet f x =\n    & b\n    let y = & c\n    match (& d) with\n    | Ok _ -> & "
                           "e\n    | Error _ ->\n"
                           "        try & f\n        with | Error _ -> ()\n        & g ((& h) ?| \"\")\n" };
    auto const result = inferred(Source);
    CHECK(result.diagnostics.empty());
    auto places = std::map<std::string, CommandPlace> {};
    auto const collect = [&](this auto const& self, auto const& node) -> void {
        if constexpr (std::is_same_v<decltype(node), syntax::Expr const&>)
            if (auto const* const command = std::get_if<syntax::CommandExpr>(&node.node))
                places.emplace(
                    std::get<syntax::ProgramStage>(command->stages.front()).program.parts.front().text,
                    result.file.commands.at(node.id));
        syntax::forEachChild(node, self);
    };
    for (auto const& statement: result.file.resolved.file.statements)
        collect(*statement);
    CHECK(places
          == std::map<std::string, CommandPlace> { { "a", Statement },
                                                   { "b", Statement },
                                                   { "c", Value },
                                                   { "d", Value },
                                                   { "e", Result },
                                                   { "f", Statement },
                                                   { "g", Result },
                                                   { "h", Value } });
}
