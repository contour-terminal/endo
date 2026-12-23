// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <format>
#include <string>
#include <string_view>
#include <vector>

#include <ide/Definition.hpp>
#include <ide/Hover.hpp>
#include <ide/TestAnalysis.hpp>

using namespace endo::frontend;
using namespace endo::ide;
using core::platform::testing::FileEntry;
using endo::ide::testing::marked;
using endo::ide::testing::Workspace;

namespace
{

/// @return The hover at the `^`: signature, effects and text, each on a line of its own if it is there.
[[nodiscard]] std::string hoverOf(std::string_view text, std::vector<FileEntry> const& files = {})
{
    auto workspace = Workspace { files };
    auto const [source, position] = marked(text);
    auto const hover = hoverAt(workspace.analyzer().analyze("/p/t.endo", source), position);
    if (!hover)
        return "nothing";
    auto result = hover->signature;
    for (auto const& effect: hover->effects)
        result += "\nuses " + effect;
    if (!hover->text.empty())
        result += "\n" + hover->text;
    return result;
}

[[nodiscard]] std::string definitionOf(std::string_view text, std::vector<FileEntry> const& files = {})
{
    auto workspace = Workspace { files };
    auto const [source, position] = marked(text);
    auto const place = definitionAt(workspace.analyzer().analyze("/p/t.endo", source), position);
    return place
               ? std::format("{}:{}:{}", place->file.generic_string(), place->range.line, place->range.column)
               : "nothing";
}

} // namespace

TEST_CASE("Hover: names of the file", "[ide][hover]")
{
    CHECK(hoverOf("/// Adds.\n///\n/// @return The sum.\nlet add a b = a + b\nlet x = a^dd 1 2")
          == "let add: i64 -> i64 -> i64\nAdds.\n\n@return The sum.");
    CHECK(hoverOf("# no text\nlet add a b = a^ + b") == "a: i64");
    CHECK(hoverOf("let rec cou^nt n = if n == 0 then 0 else count (n - 1)") == "let rec count: i64 -> i64");
    CHECK(hoverOf("let mut n = 1\nn^ <- 2") == "let mut n: i64");
    CHECK(hoverOf("let export NAME = \"a\"\nprintln NA^ME") == "let export NAME: str");
    CHECK(hoverOf("let f x =\n    /// Inside.\n    let y = x + 1\n    y^") == "y: i64\nInside.");
    CHECK(hoverOf("let say (x: str): unit\n    uses console\n  =\n    println x\nsa^y \"a\"")
          == "let say: str -> unit\nuses console");
}

TEST_CASE("Hover: a comment belongs to the definition below it only", "[ide][hover]")
{
    constexpr auto Comment = std::string_view { "/// Of the line below.\n" };
    auto const textAt = [&](std::string_view source) {
        return hoverOf(std::string { Comment }.append(source)).contains("Of the line below.");
    };
    CHECK(textAt("let f^ x = x"));
    CHECK(textAt("let rec f^ x = f x"));
    CHECK(textAt("type P^ = { x: i64 }"));
    CHECK_FALSE(textAt("let f x = x^"));
    CHECK_FALSE(textAt("let f = fun x -> x^"));
    CHECK_FALSE(textAt("let f x = let y = x in y^"));
    CHECK_FALSE(textAt("type P = { x^: i64 }"));
    CHECK_FALSE(textAt("for i in [1] do println i^"));
}

TEST_CASE("Hover: types, cases and fields", "[ide][hover]")
{
    constexpr auto Declaration = "/// A place.\ntype Point = { x: i64; y: i64 }\n";
    CHECK(hoverOf(std::string { Declaration } + "let f (p: Po^int) = p.x")
          == "type Point = { x: i64; y: i64 }\nA place.");
    CHECK(hoverOf(std::string { Declaration } + "let f (p: Point) = p.x^") == "field Point.x: i64");
    CHECK(hoverOf("type S =\n    /// Round.\n    | Circle of f64\n    | Dot\nlet c = Cir^cle 1.0")
          == "case S.Circle: f64 -> S\nRound.");
    CHECK(hoverOf("let a = So^me 1") == "case Some: i64 -> option<i64>");
}

TEST_CASE("Hover: what is built in", "[ide][hover]")
{
    auto const println = hoverOf("print^ln \"a\"");
    CHECK(println.starts_with("let println: 'a -> unit\nuses console\n"));
    CHECK(hoverOf("let n = length^ [1]") == "let length: list<'a> -> i64\n@return The number of elements.");
    CHECK(hoverOf("let n = [1].length^") == "let length: list<'a> -> i64\n@return The number of elements.");
    CHECK(hoverOf("let f (s: Si^ze) = s.bytes") == "type Size = { bytes: i64 }\nA number of bytes.");
    CHECK(hoverOf("let n = Opt^ion.map (_ + 1) (Some 1)") == "module Option");
}

TEST_CASE("Hover: names of other files", "[ide][hover]")
{
    auto const files = std::vector<FileEntry> {
        { .path = "/p/Tools.endo",
          .content = "/// Doubles.\nlet twice (n: i64): i64\n    uses clock\n  =\n    n * 2\n" }
    };
    CHECK(hoverOf("import Tools\nlet a = Tools.tw^ice 1", files)
          == "let twice: i64 -> i64\nuses clock\nDoubles.");
}

TEST_CASE("Hover: words and signs of the language", "[ide][hover]")
{
    CHECK(hoverOf("le^t x = 1").contains("Defines a value or function"));
    CHECK(hoverOf("let f = fu^n x -> x + 1").contains("without a name"));
    CHECK(hoverOf("let x = 1 |^> f").contains("Passes a value to a function"));
    CHECK(hoverOf("let x = [1] ^|> length").contains("Passes a value to a function"));
    CHECK(hoverOf("let  ^  x = 1") == "nothing");
    CHECK(hoverOf("let x = 1 # le^t") == "nothing");
    CHECK(hoverOf("let x = 1 # let^") == "nothing");
    CHECK(hoverOf("& echo let^") == "nothing");
    CHECK(hoverOf("(* a *)^let x = 1").contains("Defines a value or function"));
    CHECK(hoverOf("let x = \"le^t\"") == "nothing");
    CHECK(hoverOf("& echo le^t") == "nothing");
    CHECK(hoverOf("let x = 1\n\n\n^") == "nothing");
}

TEST_CASE("Hover: as Markdown", "[ide][hover]")
{
    auto const hover = Hover {
        .range = {}, .signature = "let f: i64", .effects = { "console", "net" }, .text = "One.\n@return Two."
    };
    CHECK(toMarkdown(hover) == "```endo\nlet f: i64\n```\n\nUses `console`, `net`\n\nOne.\n\nReturns: Two.");
}

TEST_CASE("Definition: in this file and in others", "[ide][definition]")
{
    CHECK(definitionOf("let x = 1\nlet y = x^") == "/p/t.endo:1:5");
    CHECK(definitionOf("let x = 1\nlet f x = x^") == "/p/t.endo:2:7");
    CHECK(definitionOf("import Tools\nTools.tw^ice 1",
                       { { .path = "/p/Tools.endo", .content = "\nlet twice n = n * 2" } })
          == "/p/Tools.endo:2:5");
    CHECK(definitionOf("print^ln 1") == "nothing");
    CHECK(definitionOf("let x = 1 ^ + 2") == "nothing");
}
