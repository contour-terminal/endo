// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <ctime>
#include <format>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

#include <ide/Completion.hpp>
#include <ide/Members.hpp>
#include <ide/TestAnalysis.hpp>

using namespace endo::frontend;
using namespace endo::ide;
using core::platform::testing::FileEntry;
using endo::ide::testing::marked;
using endo::ide::testing::Workspace;

namespace
{

[[nodiscard]] Completions completed(std::string_view text, std::vector<FileEntry> const& files = {})
{
    auto workspace = Workspace { files };
    auto const [source, position] = marked(text);
    return completionsAt(
        workspace.analyzer(), Catalogue::builtIn(), "/p/t.endo", SourceLines { source }, position);
}

/// @return The candidates at the `^` of one kind or of all, in their order, with a space in between.
[[nodiscard]] std::string namesAt(std::string_view text,
                                  std::optional<CandidateKind> kind = std::nullopt,
                                  std::vector<FileEntry> const& files = {})
{
    auto names = std::string {};
    for (auto const& each: completed(text, files).candidates)
        if (!kind || each.kind == *kind)
            names += (names.empty() ? "" : " ") + each.text;
    return names;
}

[[nodiscard]] bool offers(std::string_view text,
                          std::string_view name,
                          std::vector<FileEntry> const& files = {})
{
    return std::ranges::contains(completed(text, files).candidates, name, &Candidate::text);
}

[[nodiscard]] std::vector<FileEntry> tools()
{
    return { { .path = "/p/Tools.endo",
               .content = "let twice n = n * 2\n"
                          "let private hidden = 1\n"
                          "type Shape =\n    | Circle of f64\n    | Dot\n"
                          "module Text =\n    let empty = \"\"\n" },
             { .path = "/p/Tools/More.endo", .content = "" },
             { .path = "/lib/Math.endo", .content = "" } };
}

using enum CandidateKind;

} // namespace

TEST_CASE("Completion: names that are visible", "[ide][completion]")
{
    CHECK(namesAt("let a = 1\nlet f x =\n    let y = x + 1\n    ^", Local) == "x y");
    CHECK(namesAt("let a = 1\nlet f x =\n    let y = x + 1\n    y + ^\nlet b = 2", Local) == "x y");
    CHECK(namesAt("let a = 1\nlet f x = x\nlet b = ^", Value).starts_with("a"));
    CHECK_FALSE(offers("let f x = x\nlet b = ^", "x"));
    CHECK_FALSE(offers("let b = ^\nlet later = 1", "later"));
    CHECK(offers("let b = pri^", "println"));
    CHECK(offers("^", "let"));
    CHECK(offers("let x = ^", "match"));
    CHECK(offers("let x = ^", "Option"));
    CHECK(offers("let x = ^", "Some"));
}

TEST_CASE("Completion: a candidate has its type, and the word is what it replaces", "[ide][completion]")
{
    auto const result = completed("let add a b = a + b\nlet x = ad^d 1 2");
    CHECK(result.word == SourceRange { .line = 2, .column = 9, .endLine = 2, .endColumn = 12 });
    auto const add = std::ranges::find(result.candidates, "add", &Candidate::text);
    REQUIRE(add != result.candidates.end());
    CHECK(add->type == "i64 -> i64 -> i64");
    CHECK(add->kind == Function);
    auto const println = std::ranges::find(result.candidates, "println", &Candidate::text);
    REQUIRE(println != result.candidates.end());
    CHECK(println->builtin == "println");
    CHECK(completed("let x = ^").word
          == SourceRange { .line = 1, .column = 9, .endLine = 1, .endColumn = 9 });
}

TEST_CASE("Completion: behind a dot", "[ide][completion]")
{
    constexpr auto Point = std::string_view { "type P = { x: i64; y: i64 }\n" };
    CHECK(namesAt(std::format("{}let f (p: P) = p.^", Point), Field) == "x y");
    CHECK(namesAt(std::format("{}let f (p: P) =\n    let a = 1\n    p.^\nlet z = 1", Point), Field) == "x y");
    CHECK(namesAt(std::format("{}let f (p: option<P>) = p?.^", Point), Field) == "x y");
    CHECK(offers(std::format("{}let norm (p: P) = p.x\nlet f (p: P) = p.^", Point), "norm"));
    CHECK(offers("let n = [1].^", "length"));
    CHECK_FALSE(offers("let n = [1].^", "println"));
    CHECK_FALSE(offers("let n = [1].^", "let"));
    CHECK(offers("let n = Option.^", "map"));
    CHECK(offers("let n = (Some 1).^", "isSome"));
    CHECK(offers("let f x = [x].^", "length"));
    CHECK(offers("let f (s: Size) = s.^", "bytes"));
    CHECK(namesAt("type Port = P where true\ntype P = { x: i64 }\nlet f (p: Port) = p.^", Field) == "x");
    CHECK(namesAt("let n = nothing.^").empty());
}

TEST_CASE("Completion: the parts of values that it offers are known to the checker", "[ide][completion]")
{
    for (auto const* const type: { "(i64, str, bool)",
                                   "ref<i64>",
                                   "option<i64>",
                                   "result<i64, str>",
                                   "list<i64>",
                                   "str",
                                   "Size",
                                   "DateTime",
                                   "FileInfo" })
        for (auto const& each: completed(std::format("let f (v: {}) = v.^", type)).candidates)
        {
            auto workspace = Workspace {};
            auto const analysis = workspace.analyzer().analyze(
                "/p/t.endo", std::format("let f (v: {}) =\n    let _ = v.{}\n    1", type, each.text));
            CAPTURE(type, each.text);
            CHECK(std::ranges::none_of(analysis.diagnostics(), [](Diagnostic const& diagnostic) {
                return diagnostic.message.contains("no field");
            }));
        }
}

TEST_CASE("Completion: behind |>", "[ide][completion]")
{
    auto const candidates = completed("let own (xs: list<i64>) = xs\nlet a = [1]\nlet n = a |> ^").candidates;
    REQUIRE_FALSE(candidates.empty());
    CHECK(candidates.front().text == "own");
    auto const rankOf = [&](std::string_view name) {
        auto const found = std::ranges::find(candidates, name, &Candidate::text);
        return found == candidates.end() ? 99 : int { found->rank };
    };
    CHECK(rankOf("map") < rankOf("trim"));
    CHECK(rankOf("a") == 99);
    CHECK(rankOf("let") == 99);
    CHECK(rankOf("Option") < 99);
    // Its arguments are ordinary expressions.
    CHECK(offers("let a = 1\nlet n = [1] |> map ^", "a"));
}

TEST_CASE("Completion: modules", "[ide][completion]")
{
    CHECK(namesAt("import ^", std::nullopt, tools()) == "Math Tools");
    CHECK(namesAt("import To^", std::nullopt, tools()) == "Math Tools");
    CHECK(namesAt("import Tools.^", std::nullopt, tools()) == "More");
    CHECK(namesAt("import Tools\nlet a = Tools.^", std::nullopt, tools()) == "Circle Dot Shape Text twice");
    CHECK(namesAt("import Tools\nlet a = Tools.Text.^", std::nullopt, tools()) == "empty");
    CHECK(namesAt("import Tools\nlet a = Tools.Shape.^", std::nullopt, tools()) == "Circle Dot");
    CHECK(namesAt("import Tools\nlet f (s: Tools.^) = s", std::nullopt, tools()) == "Shape Text");
    CHECK(offers("import Tools\nopen ^", "Tools", tools()));
    CHECK(offers("import Tools\nopen Tools with (^", "twice", tools()));
    CHECK(offers("import Tools\nopen Tools\nlet a = ^", "twice", tools()));
    CHECK_FALSE(offers("import Tools\nlet a = ^", "twice", tools()));
    CHECK(offers("import Tools\nlet a = ^", "Tools", tools()));
    CHECK(namesAt("module Inner =\n    let one = 1\nlet a = Inner.^") == "one");
}

TEST_CASE("Completion: types and patterns", "[ide][completion]")
{
    CHECK(offers("type P = { x: i64 }\nlet f (p: ^", "P"));
    CHECK(offers("let f (p: ^) = p", "i64"));
    CHECK(offers("let f (p: list<^>) = p", "Size"));
    CHECK_FALSE(offers("let f (p: ^) = p", "println"));
    constexpr auto Shape = std::string_view { "type S =\n    | Circle of f64\n    | Dot\n" };
    CHECK(namesAt(std::format("{}let f s =\n    match s with\n    | ^", Shape), Case)
          == "Circle Dot Error None Ok Some");
    CHECK(namesAt(std::format("{}let f s =\n    match s with\n    | Dot -> 1\n    | Ci^ -> 2", Shape), Case)
          == "Circle Dot Error None Ok Some");
    CHECK(namesAt("type P = { x: i64; y: i64 }\nlet f (p: P) =\n    match p with\n    | { x; ^ } -> 1")
              .starts_with("x y"));
}

TEST_CASE("Completion: fields in braces", "[ide][completion]")
{
    constexpr auto Point = std::string_view { "type P = { width: i64; height: i64 }\n" };
    CHECK(namesAt(std::format("{}let f (p: P) = {{ p with ^ }}", Point)) == "height width");
    CHECK(offers(std::format("{}let p = {{ ^ }}", Point), "width"));
    CHECK(offers(std::format("{}let a = 1\nlet p = {{ width = ^ }}", Point), "a"));
}

TEST_CASE("Completion: in a command", "[ide][completion]")
{
    auto const program = completed("& ec^");
    REQUIRE(program.command);
    CHECK(program.command->part == CommandPart::Program);
    CHECK(program.command->text == "ec");
    CHECK(std::ranges::contains(program.candidates, "echo", &Candidate::text));
    CHECK(completed("& ^").command);
    // A value in a command is an expression.
    auto const value = completed("let a = 1\n& echo (^)");
    CHECK_FALSE(value.command);
    CHECK(std::ranges::contains(value.candidates, "a", &Candidate::text));
}

TEST_CASE("Completion: the argument of a command", "[ide][completion]")
{
    // The program, the number of the argument, its text in front of the cursor, and its columns.
    auto const placeAt = [](std::string_view text) {
        auto const result = completed(text);
        CHECK(result.candidates.empty());
        if (!result.command)
            return std::string { "nothing" };
        auto const& place = *result.command;
        return std::format("{} {}{} '{}' {}-{}",
                           place.program,
                           place.part == CommandPart::File ? "file " : "",
                           place.argument,
                           place.text,
                           place.range.column,
                           place.range.endColumn);
    };
    CHECK(placeAt("& git log ^") == "git 2 '' 11-11");
    CHECK(placeAt("& git log ^ --all") == "git 2 '' 11-11");
    CHECK(placeAt("& ls | grep a^") == "grep 1 'a' 13-14");
    CHECK(placeAt("& cat src/ma^") == "cat 1 'src/ma' 7-13");
    CHECK(placeAt("& cat src/ma^in.cpp next") == "cat 1 'src/ma' 7-19");
    CHECK(placeAt("& cat 2024^") == "cat 1 '2024' 7-11");
    CHECK(placeAt("& tar xf 1.^") == "tar 2 '1.' 10-12");
    CHECK(placeAt("& cat \"my fi^\"") == "cat 1 '\"my fi' 7-14");
    CHECK(placeAt("& cat ~/a^") == "cat 1 '~/a' 7-10");
    CHECK(placeAt("& ls --al^") == "ls 1 '--al' 6-10");
    CHECK(placeAt("& sort < in^") == "sort file 0 'in' 10-12");
    CHECK(placeAt("& sort a > ou^t b") == "sort file 0 'ou' 12-15");
}

TEST_CASE("Completion: modules around the place", "[ide][completion]")
{
    constexpr auto Outer = std::string_view { "module Outer =\n    module Inner =\n        let one = 1\n" };
    CHECK(namesAt(std::format("{}    let two = Inner.^", Outer)) == "one");
    CHECK(namesAt(std::format("{}    let two = Inner.^\nlet three = 3", Outer)) == "one");
    CHECK(namesAt(std::format("{}let two = Outer.Inner.^", Outer)) == "one");
    CHECK(namesAt(std::format("{}let two = Inner.^", Outer)).empty());
}

TEST_CASE("Completion: an open at the top means a module at the top", "[ide][completion]")
{
    constexpr auto Source = std::string_view { "module Inner =\n    let right = 1\nopen Inner\n"
                                               "module Outer =\n    module Inner =\n        let wrong = 1\n"
                                               "    let a = ^\n" };
    CHECK(offers(Source, "right"));
    CHECK_FALSE(offers(Source, "wrong"));
}

TEST_CASE("Completion: where nothing is to be offered", "[ide][completion]")
{
    CHECK(namesAt("# a ^").empty());
    CHECK(namesAt("(* a ^ *)").empty());
    CHECK(namesAt("let s = \"a ^\"").empty());
    CHECK(namesAt("(* a\nimport ^\n*)", std::nullopt, tools()).empty());
    CHECK(namesAt("let s = \"a\nimport ^\"", std::nullopt, tools()).empty());
    CHECK(namesAt("import .^", std::nullopt, tools()).empty());
    CHECK(namesAt("let ^").empty());
    CHECK(namesAt("let na^").empty());
    CHECK(namesAt("let f x^ = 1").empty());
    CHECK(namesAt("let f = fun ^").empty());
    CHECK(namesAt("let x = 12^").empty());
    CHECK(namesAt("let x = 1.^").empty());
    CHECK(offers("let a = 1\nlet s = $\"x {^} y\"", "a"));
}

TEST_CASE("Completion: every place in a source gives a result", "[ide][completion]")
{
    constexpr auto Sample = std::string_view {
        "import Tools\ntype P = { x: i64 }\nlet f (p: P) =\n    match Some p with\n    | Some { x } -> x |> "
        "Tools.twice\n"
        "    | None -> 0\n& echo (f { x = 1 }) \"a\" # b\nlet g = [for i in [1] -> $\"{i}\"]\n"
    };
    auto workspace = Workspace { tools() };
    for (auto const length: std::views::iota(std::size_t { 0 }, Sample.size() + 1))
        for (auto const& source: { std::string { Sample }, std::string { Sample.substr(0, length) } })
        {
            auto const lines = SourceLines { source };
            auto const position = lines.positionAt(length);
            auto const result =
                completionsAt(workspace.analyzer(), Catalogue::builtIn(), "/p/t.endo", lines, position);
            CAPTURE(source, length);
            CHECK(startOf(result.word) <= position);
            CHECK(position <= endOf(result.word));
            CHECK(std::ranges::none_of(result.candidates, &std::string::empty, &Candidate::text));
        }
}

TEST_CASE("Completion: time in a file with many functions", "[.][ide][completion][time]")
{
    auto source = std::string {};
    for (auto const index: std::views::iota(0, 200))
        source += std::format("let function{} a b =\n    let sum = a + b\n    sum * {}\n", index, index);
    source += "let last = [1] |> map ";
    auto workspace = Workspace {};
    auto const lines = SourceLines { source };
    auto const position = lines.positionAt(source.size());
    auto const start = std::clock();
    auto const result =
        completionsAt(workspace.analyzer(), Catalogue::builtIn(), "/p/t.endo", lines, position);
    auto const seconds = static_cast<double>(std::clock() - start) / CLOCKS_PER_SEC;
    WARN(std::format(
        "{} candidates in {} bytes: {:.1f} ms", result.candidates.size(), source.size(), seconds * 1000));
    CHECK(seconds < 1.0);
}
