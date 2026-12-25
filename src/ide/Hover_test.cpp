// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <format>
#include <ranges>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/Fixes.hpp>
#include <frontend/check/EffectPlaces.hpp>
#include <frontend/syntax/TestCorpus.hpp>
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

/// @param signature Names the effect.
/// @return The effect, with the level of locks if there is one behind the name.
[[nodiscard]] endo::typedtree::EffectSet shownAs(endo::typedtree::EffectInfo const& info,
                                                 std::string_view signature)
{
    auto const name = std::string { info.name } + " ";
    auto const found = signature.find(name);
    if (info.effect != endo::typedtree::Effect::Shared || found == std::string_view::npos)
        return { info.effect };
    auto level = std::uint32_t { 0 };
    auto const text = signature.substr(found + name.size());
    auto const [end, error] = std::from_chars(text.data(), text.data() + text.size(), level);
    return error == std::errc {} ? endo::typedtree::EffectSet::locksFrom(level)
                                 : endo::typedtree::EffectSet { info.effect };
}

/// @return The hover at the `^`: signature, effects, what is not known, and text, each on a line of its own
/// if
///         it is there.
[[nodiscard]] std::string hoverOf(std::string_view text,
                                  std::vector<FileEntry> const& files = {},
                                  EffectChecks effects = EffectChecks::Off,
                                  std::string const& path = "/p/t.endo")
{
    auto workspace = Workspace { files, effects };
    auto const [source, position] = marked(text);
    auto const hover = hoverAt(workspace.analyzer().analyze(path, source), position);
    if (!hover)
        return "nothing";
    auto result = hover->signature;
    for (auto const& effect: hover->effects)
        result += "\nuses " + effect;
    for (auto const& remark: hover->remarks)
        result += "\n" + remark;
    if (!hover->text.empty())
        result += "\n" + hover->text;
    return result;
}

/// @return The first lines of the hover where effects are checked, without the comment of something built in.
[[nodiscard]] std::string checkedHoverOf(std::string_view text, std::vector<FileEntry> const& files = {})
{
    return hoverOf(text, files, EffectChecks::On);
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
    CHECK(hoverOf("let n = length^ [1]") == "let length: list<'a> -> i64\nThe number of elements.");
    CHECK(hoverOf("let n = [1].length^") == "let length: list<'a> -> i64\nThe number of elements.");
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

TEST_CASE("Hover: the effects of functions", "[ide][hover][effects]")
{
    auto const load = std::string { "type Config = { text: str }\n"
                                    "let load (path: str): result<Config, str>\n    uses fs.read\n  =\n"
                                    "    match File.readAll path with\n    | Ok text -> Ok { text = text }\n"
                                    "    | Error e -> Error \"no\"\n" };
    CHECK(checkedHoverOf(load + "ignore (lo^ad \"a\")")
          == "let load : (path: str) -> result<Config, str> uses fs.read");
    // What is not declared is what was found.
    CHECK(checkedHoverOf("uses console\n\nlet say (x: i64) = println x\nsa^y 1")
          == "let say : (x: i64) -> unit uses console");
    CHECK(checkedHoverOf("let add^ a b = a + b\nignore (add 1 2)")
          == "let add : (a: i64) -> (b: i64) -> i64");
    CHECK(checkedHoverOf("let show^ x = $\"{x}\"\nignore (show 1)")
          == "let show<'a: refFree> : (x: 'a) -> str");
    CHECK(checkedHoverOf("let x^ = 1\nignore x") == "let x : i64");
}

TEST_CASE("Hover: the effects of what is built in", "[ide][hover][effects]")
{
    CHECK(
        checkedHoverOf("uses console\n\nprint^ln 1").starts_with("let println : 'a -> unit uses console\n"));
    CHECK(checkedHoverOf("ignore (ma^p (_ + 1) [1])")
              .starts_with("let map : (convert: 'a -> 'b) -> (xs: list<'a>) -> list<'b>\n"));
    CHECK(checkedHoverOf("ignore (So^me 1)") == "case Some : i64 -> option<i64>");
}

TEST_CASE("Hover: the effects of local names", "[ide][hover][effects]")
{
    CHECK(checkedHoverOf("uses console\n\nlet f () =\n    let say (x: i64) = println x\n    sa^y 1\nf ()")
          == "say : (x: i64) -> unit uses console");
    // It calls the parameter of the function around it, so it is not without effects.
    CHECK(checkedHoverOf("let f (g: i64 -> i64) =\n    let twice (x: i64) = g (g x)\n    twi^ce 1\n"
                         "ignore (f (_ + 1))")
          == "twice : (x: i64) -> i64\neffects not known");
    CHECK(checkedHoverOf("let f (g: i64 -> i64) = g^ 1\nignore (f (_ + 1))")
          == "g : i64 -> i64\neffects not known");
    CHECK(checkedHoverOf("uses console\n\nlet f (g: i64 -> unit uses console) = g^ 1\nf println")
          == "g : i64 -> unit uses console");
}

TEST_CASE("Hover: the effects of fields, cases and properties", "[ide][hover][effects]")
{
    constexpr auto Types = std::string_view { "uses console\n\ntype Job = { run: i64 -> unit uses console }\n"
                                              "type Step = | Go of (i64 -> unit uses console) | Stop\n" };
    CHECK(checkedHoverOf(std::string { Types } + "let f (j: Job) = j.ru^n 1\nf { run = println }")
          == "field Job.run : i64 -> unit uses console");
    CHECK(checkedHoverOf(std::string { Types } + "ignore (G^o println)")
          == "case Step.Go : (i64 -> unit uses console) -> Step");
    CHECK(checkedHoverOf("uses env\n\nlet home with get () = env \"HOME\" ?| \"\"\nignore ho^me")
          == "property home : str\n    get uses env");
    CHECK(checkedHoverOf("uses state\n\nlet mut n = 1\nn <- 2\nignore n^")
          == "let mut n : i64\n    get uses state");
}

TEST_CASE("Hover: the halves of a property", "[ide][hover][effects]")
{
    auto const ofShell = [](std::string_view source) {
        return hoverOf(source, {}, EffectChecks::On, "/p/init.endo");
    };
    CHECK(ofShell("uses state\n\nignore Prompt.spa^cing")
          == "property spacing : i64\n    get uses state\n    set uses state");
    CHECK(ofShell("uses state\n\nignore Shell.isInter^active")
          == "property isInteractive : bool\n    get uses state");
    // Any function can be given to it.
    CHECK(ofShell("uses state\n\nPrompt.indi^cator <- (fun () -> \"> \")")
          == "property indicator: unit -> str\n    set uses state\nmay have further effects");

    constexpr auto Level =
        std::string_view { "let Level\n    with get (): i64 = 1\n    and set (v: i64): unit\n"
                           "        uses console\n      = println v\n" };
    CHECK(checkedHoverOf(std::string { Level } + "Lev^el <- 2")
          == "property Level : i64\n    get\n    set uses console");
    CHECK(checkedHoverOf("uses console\n\nimport Tools\nTools.Lev^el <- 2",
                         { { .path = "/p/Tools.endo", .content = std::string { Level } } })
          == "property Level : i64\n    get\n    set uses console");
    // It can only be written.
    CHECK(checkedHoverOf("uses console\n\nlet out with set (v: i64) = println v\nou^t <- 2")
          == "property out : i64\n    set uses console");
}

TEST_CASE("Hover: a local function that makes a text", "[ide][hover][effects]")
{
    CHECK(checkedHoverOf("let f () =\n    let show x = $\"{x}\"\n    sho^w 1 + show \"a\"\nignore (f ())")
          == "show<'a: refFree> : (x: 'a) -> str");
    // Through another one, and beside a variable of the function around it.
    CHECK(checkedHoverOf("let f () =\n    let show x = $\"{x}\"\n    let twice x = show x + show x\n"
                         "    twi^ce 1 + twice \"a\"\nignore (f ())")
          == "twice<'a: refFree> : (x: 'a) -> str");
    CHECK(
        checkedHoverOf("let f () =\n    let same x = x\n    ignore (same \"a\")\n    sam^e 1\nignore (f ())")
        == "same : (x: 'a) -> 'a");
    CHECK(checkedHoverOf("let f a =\n    let show x = ($\"{x}\", a)\n    ignore (sho^w 1)\n    show \"a\"\n"
                         "ignore (f 1)")
          == "show<'b: refFree> : (x: 'b) -> (str, 'a)");
    // After an error, nobody has looked.
    CHECK(checkedHoverOf("let f () =\n    let show x = $\"{x}\"\n    sho^w 1\nlet wrong: i64 = \"a\"")
              .contains("\neffects not known"));
}

TEST_CASE("Hover: what a signature says besides the type", "[ide][hover][effects]")
{
    constexpr auto Half = std::string_view { "let half (n: i64): i64\n    requires n > 0\n  = n / 2\n" };
    constexpr auto Remark = std::string_view { "\nhas conditions that are not shown here" };
    CHECK(checkedHoverOf(std::string { Half } + "ignore (ha^lf 2)")
          == std::string { "let half : (n: i64) -> i64" }.append(Remark));
    CHECK(checkedHoverOf("import Tools\nignore (Tools.ha^lf 2)",
                         { { .path = "/p/Tools.endo", .content = std::string { Half } } })
          == std::string { "let half : (n: i64) -> i64" }.append(Remark));
    CHECK(
        checkedHoverOf("let f () =\n    let half (n: i64 where self > 0) = n / 2\n    ha^lf 2\nignore (f ())")
        == std::string { "half : (n: i64) -> i64" }.append(Remark));
    CHECK(checkedHoverOf("let f (n: i64 where self > 0) = n^\nignore (f 1)")
          == std::string { "n : i64" }.append(Remark));

    constexpr auto Count =
        std::string_view { "let rec count (n: i64): i64 = if n <= 0 then 0 else count (n - 1)\n" };
    CHECK(checkedHoverOf(std::string { Count } + "ignore (cou^nt 2)")
          == "let rec count : (n: i64) -> i64\nwhether it ends waits for a proof");
    // The code around a local function has such a loop, so nobody knows whether it runs it.
    CHECK(checkedHoverOf(std::string { Count }
                         + "let f () =\n    let g (n: i64) = count n\n    g^ 1\nignore (f ())")
          == "g : (n: i64) -> i64\nwhether it ends is not known");
    CHECK(checkedHoverOf(std::string { Count }
                         + "let f () =\n    let g (n: i64) = n\n    g^ 1\nignore (f (), count 1)")
          == "g : (n: i64) -> i64");
}

TEST_CASE("Hover: the effects of names of other files", "[ide][hover][effects]")
{
    auto const tools = [](std::string_view content) {
        return std::vector<FileEntry> { { .path = "/p/Tools.endo", .content = std::string { content } } };
    };
    CHECK(checkedHoverOf("uses console\n\nimport Tools\nTools.sa^y 1",
                         tools("let say (x: i64): unit\n    uses console\n  = println x\n"))
          == "let say : (x: i64) -> unit uses console");
}

TEST_CASE("Hover: effects that are not known are not passed over", "[ide][hover][effects]")
{
    // After an error, nobody has looked for effects. What is declared counts all the same.
    constexpr auto Broken = std::string_view { "\nlet wrong: i64 = \"a\"" };
    CHECK(checkedHoverOf(std::string { "let f^ (x: i64) = x" }.append(Broken))
          == "let f : (x: i64) -> i64\neffects not known");
    CHECK(checkedHoverOf(
              std::string { "let f^ (x: i64): unit\n    uses console\n  = println x" }.append(Broken))
          == "let f : (x: i64) -> unit uses console\nmay have further effects");
    CHECK(checkedHoverOf(std::string { "let x^ = 1" }.append(Broken)) == "let x : i64");
    CHECK(toMarkdown({ .range = {},
                       .signature = "f",
                       .effects = {},
                       .text = "One.",
                       .remarks = { "effects not known" } })
          == "```endo\nf\n```\n\neffects not known\n\nOne.");
}

namespace
{
/// Is behind a definition and keeps its effects from being looked for.
constexpr auto Error = std::string_view { "\nlet wrong: i64 = \"a\"\n" };

[[nodiscard]] std::vector<FileEntry> toolsWith(std::string_view content)
{
    return { { .path = "/p/Tools.endo", .content = std::string { content } } };
}
} // namespace

TEST_CASE("Hover: a written uses does not hide what is not known", "[ide][hover][effects]")
{
    // A local function that calls a parameter of the function around it, whatever it says.
    auto const inner = [](std::string_view uses) {
        return checkedHoverOf(std::format("let outer (f: unit -> unit) =\n    let inner ()\n        uses {}\n"
                                          "      =\n        f ()\n    inn^er ()\nouter (fun () -> ())\n",
                                          uses));
    };
    CHECK(inner("none") == "inner : unit -> unit\nmay have further effects");
    CHECK(inner("console") == "inner : unit -> unit uses console\nmay have further effects");
    // The effects inside of a type stay, also if the function gives out another one, or after an error.
    constexpr auto Make = std::string_view { "let ma^ke (): (i64 -> unit uses console)\n    uses env\n  =\n"
                                             "    ignore (env \"A\")\n    fun x -> println x\n" };
    CHECK(checkedHoverOf(std::string { Make }.append(Error))
          == "let make : unit -> (i64 -> unit uses console) uses env\nmay have further effects");
    CHECK(checkedHoverOf("uses console, env\n\nlet f () =\n    let make (): (i64 -> unit uses console)\n"
                         "        uses env\n      =\n        ignore (env \"A\")\n        fun x -> println x\n"
                         "    ma^ke () 1\nf ()")
          == "make : unit -> (i64 -> unit uses console) uses env");
    CHECK(checkedHoverOf(std::string { "let f^ (g: i64 -> unit uses net) = g 1" }.append(Error))
          == "let f : (g: i64 -> unit uses net) -> unit\neffects not known");
    CHECK(checkedHoverOf("import Tools\nTools.f^ println",
                         toolsWith(std::string { "let f (g: i64 -> unit uses net): unit\n"
                                                 "    uses console\n  = g 1" }
                                       .append(Error)))
          == "let f : (g: i64 -> unit uses net) -> unit uses console\nmay have further effects");
    // What a value is written to be.
    CHECK(checkedHoverOf(std::string { "let f^: i64 -> unit uses console = println" }.append(Error))
          == "let f : i64 -> unit uses console\nmay have further effects");
}

TEST_CASE("Hover: a variable can always change", "[ide][hover][effects]")
{
    CHECK(checkedHoverOf(std::string { "let mut n^ = 1\nn <- 2" }.append(Error))
          == "let mut n : i64\n    get uses state");
    CHECK(checkedHoverOf("import Tools\nignore Tools.n^",
                         toolsWith(std::string { "let mut n: i64 = 1" }.append(Error)))
          == "let mut n : i64\n    get uses state");
    CHECK(checkedHoverOf("import Tools\nignore Tools.n^", toolsWith("let mut n: i64 = 1\n"))
          == "let mut n : i64\n    get uses state");
    // The accessors of a property are known from its head.
    CHECK(
        checkedHoverOf(std::string { "let ho^me with get ()\n    uses env\n  = env \"HOME\"" }.append(Error))
            .ends_with("\n    get uses env\nmay have further effects"));
}

TEST_CASE("Hover: what is not declared is shown", "[ide][hover][effects]")
{
    auto const inTools = [](std::string_view text) {
        return hoverOf(text, {}, EffectChecks::On, "/p/Tools.endo");
    };
    CHECK(inTools("let f^ (x: i64): unit = println x\n")
          == "let f : (x: i64) -> unit\nnot declared: console");
    CHECK(checkedHoverOf("import Tools\nTools.f^ 1", toolsWith("let f (x: i64): unit = println x\n"))
          == "let f : (x: i64) -> unit\nnot declared: console");
    CHECK(inTools("let f^ (x: i64): unit\n    uses net\n  = println x\n")
          == "let f : (x: i64) -> unit uses net\nnot declared: console");
    // Who calls it, does it too.
    CHECK(inTools("let f (x: i64): unit = println x\nlet g^ (x: i64): unit = f x\n")
          == "let g : (x: i64) -> unit\nmay have further effects");
    CHECK(inTools(
              "let f (x: i64): unit = println x\nlet private g (x: i64) = f x\nlet h (x: i64): unit = g^ x\n")
          == "let private g : (x: i64) -> unit\nmay have further effects");
    CHECK(checkedHoverOf("import Tools\nlet g^ (x: i64) = Tools.f x\nlet h (x: i64) = x\ng 1\nignore (h 1)",
                         toolsWith("let f (x: i64): unit = println x\n"))
          == "let g : (x: i64) -> unit\nmay have further effects");
    CHECK(checkedHoverOf("import Tools\nlet g (x: i64) = Tools.f x\nlet h^ (x: i64) = x\ng 1\nignore (h 1)",
                         toolsWith("let f (x: i64): unit = println x\n"))
          == "let h : (x: i64) -> i64");
    // The halves of a property, and what `process` implies.
    constexpr auto Home = std::string_view { "let Home with get (): str = env \"HOME\" ?| \"\"\n" };
    CHECK(checkedHoverOf("import Tools\nignore Tools.Ho^me", toolsWith(Home))
          == "property Home : str\n    get\nnot declared: env");
    CHECK(inTools("let f^ (x: i64): unit\n    uses process\n  = println x\n")
          == "let f : (x: i64) -> unit uses process");
    // An exported function never counts the parameters that it takes as something undeclared.
    CHECK(inTools("let f^ (g: i64 -> unit): unit = g 1\n") == "let f : (g: i64 -> unit) -> unit");
}

TEST_CASE("Hover: who closes what goes in and comes out", "[ide][hover]")
{
    constexpr auto New = std::string_view { "\ngives a new value: whoever calls it closes it" };
    constexpr auto Unknown = std::string_view { "\nwho closes the result is not known" };
    auto const files = std::vector<FileEntry> {
        { .path = "/p/Tools.endo",
          .content = "let make (p: str): result<FileHandle, str>\n    uses fs.read, fs.write\n"
                     "  = File.open p \"r\"\n"
                     "let hand (work: FileHandle -> unit) (h: FileHandle): unit = work h\n" }
    };
    // It is known whether effects are checked or not.
    for (auto const effects: { EffectChecks::Off, EffectChecks::On })
    {
        auto const hover = [&](std::string_view text) {
            return hoverOf(text, files, effects);
        };
        CHECK(hover("import Tools\nlet use a = (Tools.ma^ke \"a\")?").contains(New));
        CHECK(hover("import Tools\nlet f (h: FileHandle) = Tools.ha^nd ignore h")
                  .contains("\ngives 'h' to 'work', which may keep it"));
        // Of two definitions of a script, the one that is meant counts.
        CHECK(hover("let f (h: FileHandle) = h\nlet f^ (p: str) = File.open p \"r\"").contains(New));
        CHECK_FALSE(hover("let f^ (h: FileHandle) = h\nlet f (p: str) = File.open p \"r\"").contains("\n"));
        // Local ones.
        CHECK(hover("let f () =\n    let ma^ke (p: str) = File.open p \"r\"\n    make \"a\"").contains(New));
        CHECK_FALSE(hover("let f (h: FileHandle) =\n    let get^ () = h\n    get ()").contains("clos"));
        CHECK(hover("let f (work: FileHandle -> FileHandle) (h: FileHandle) = wo^rk h").contains(Unknown));
        // What is built in.
        CHECK(hover("let f (p: str) = File.op^en p \"r\"").contains(New));
        CHECK_FALSE(hover("let f (xs: list<i64>) = hea^d xs").contains("clos"));
        CHECK(hover("let f (xs: list<i64>) = ma^p (_ + 1) xs")
                  .contains("\ngives 'xs' to 'convert', which may keep it"));
        CHECK_FALSE(hover("let f (xs: list<i64>) = ma^p (_ + 1) xs").contains("clos"));
        CHECK_FALSE(hover("print^ln 1").contains("clos"));
        CHECK_FALSE(hover("ex^it 1").contains("clos"));
        CHECK_FALSE(hover("ignore (So^me 1)").contains("clos"));
    }
}

TEST_CASE("Hover: definitions that a later one hides", "[ide][hover][effects]")
{
    CHECK(checkedHoverOf("let mut n^ = 1\nn <- 2\nlet n = 5\nignore n")
          == "let mut n : i64\n    get uses state");
    CHECK(checkedHoverOf("let n^ = 5\nignore n\nlet mut n = 1\nn <- 2") == "let n : i64");
    constexpr auto Two = std::string_view { "let f (n: i64)\n    requires n > 0\n  = n\nignore (f 1)\n"
                                            "let f (n: i64) = n\nignore (f 1)\n" };
    auto const first = std::string { Two }.insert(5, "^");
    auto const second = std::string { Two }.insert(Two.rfind("let f") + 5, "^");
    CHECK(checkedHoverOf(first) == "let f : (n: i64) -> i64\nhas conditions that are not shown here");
    CHECK(checkedHoverOf(second) == "let f : (n: i64) -> i64");
    // A property that hides another one has only its own halves.
    CHECK(checkedHoverOf("let p with get () = 1\nignore p\nlet p^ with set (v: i64) = ignore v\np <- 2")
          == "property p : i64\n    set");
}

TEST_CASE("Hover: a parameter of a local function that nobody calls", "[ide][hover][effects]")
{
    auto const inn = [](std::string_view rest) {
        return checkedHoverOf(
            std::format("let f () =\n    let mid (h: i64 -> i64) =\n        let inn (y: i64) = h y\n"
                        "        in^n 1\n{}\nignore (f ())",
                        rest));
    };
    CHECK(inn("    1") == "inn : (y: i64) -> i64\neffects not known");
    // Also if only something calls it that nobody calls.
    CHECK(inn("    let more (k: i64 -> i64) = mid k\n    1") == "inn : (y: i64) -> i64\neffects not known");
    // All its uses are known here.
    CHECK(inn("    mid (fun x -> x)") == "inn : (y: i64) -> i64");
}

TEST_CASE("Hover: a variable that holds a function", "[ide][hover][effects]")
{
    constexpr auto Rest = std::string_view { "    act <- (fun () -> println 1)\n    act ()\nf ()\n" };
    CHECK(checkedHoverOf(
              std::string { "uses console\n\nlet f () =\n    let mut a^ct = fun () -> ()\n" }.append(Rest))
          == "act : unit -> unit\nmay have further effects");
    CHECK(checkedHoverOf(
              std::string { "uses console\n\nlet f () =\n    let mut a^ct = fun () -> println 2\n" }.append(
                  Rest))
          == "act : unit -> unit uses console\nmay have further effects");
    CHECK(checkedHoverOf("let f () =\n    let a^ct = fun () -> ()\n    act ()\nf ()")
          == "act : unit -> unit");
}

TEST_CASE("Hover: a function that does more than its type allows", "[ide][hover][effects]")
{
    constexpr auto F = std::string_view { "let private f (x: i64): unit\n    uses none\n  = println x\n" };
    auto const both = [](std::string const& source, std::string const& name, std::string_view expected) {
        INFO(source);
        auto marked = source;
        marked.insert(source.find("let " + name) + 5, "^");
        CHECK(hoverOf(marked, {}, EffectChecks::On, "/p/Tools.endo") == expected);
        CHECK(checkedHoverOf(std::format("import Tools\nignore Tools.{}^", name), toolsWith(source))
              == expected);
    };
    both(
        std::string { F } + "let h: i64 -> unit = f\n", "h", "let h : i64 -> unit\nmay have further effects");
    both("let h: i64 -> unit = println\n", "h", "let h : i64 -> unit\neffects not known");
    both(std::string { F } + "let mk (): (i64 -> unit) = f\n",
         "mk",
         "let mk : unit -> (i64 -> unit)\nmay have further effects");
    both("let mk (): (i64 -> unit) = println\n", "mk", "let mk : unit -> (i64 -> unit)\neffects not known");
    // A record that holds such a function, and who calls one.
    constexpr auto Job =
        std::string_view { "type Job = { run: i64 -> unit uses none }\nlet job: Job = { run = println }\n" };
    CHECK(checkedHoverOf(std::string { Job } + "ignore jo^b") == "let job : Job\neffects not known");
    CHECK(checkedHoverOf("import Tools\nignore Tools.jo^b", toolsWith(Job))
          == "let job : Tools.Job\neffects not known");
    both("let h: i64 -> unit = println\nlet go (n: i64): unit = h n\n",
         "go",
         "let go : (n: i64) -> unit\neffects not known");
    CHECK(checkedHoverOf("import Tools\nlet g^ (n: i64) = Tools.h n\ng 1",
                         toolsWith("let h: i64 -> unit = println\n"))
          == "let g : (n: i64) -> unit\neffects not known");
    // What holds no function says nothing.
    both("let h: i64 -> unit = println\nlet n: i64 = 1\n", "n", "let n : i64");
}

TEST_CASE("Hover: a recursion that is not declared reaches the callers", "[ide][hover][effects]")
{
    constexpr auto Gcd =
        std::string_view { "let rec gcd (a: i64) (b: i64): i64 = if b == 0 then a else gcd b (a % b)\n"
                           "let go (n: i64): i64 = gcd n 2\nlet same (n: i64): i64 = n\n" };
    auto const inTools = [&](std::string_view name) {
        auto marked = std::string { Gcd };
        marked.insert(marked.find(name) + 1, "^");
        return hoverOf(marked, {}, EffectChecks::On, "/p/Tools.endo");
    };
    CHECK(inTools("gcd (").ends_with("\nnot declared: diverge"));
    CHECK(inTools("go (") == "let go : (n: i64) -> i64\nmay have further effects");
    CHECK(inTools("same (") == "let same : (n: i64) -> i64");
    CHECK(checkedHoverOf("import Tools\nignore (Tools.g^o 1)", toolsWith(Gcd))
          == "let go : (n: i64) -> i64\nmay have further effects");
    CHECK(checkedHoverOf("import Tools\nlet f^ (n: i64) = Tools.go n\nignore (f 1)", toolsWith(Gcd))
          == "let f : (n: i64) -> i64\nmay have further effects");
    // A local function that breaks its promise.
    CHECK(checkedHoverOf("let f^ () =\n    let say (x: i64)\n        uses none\n      =\n        println x\n"
                         "    say 1\nf ()")
          == "let f : unit -> unit\nmay have further effects");
}

TEST_CASE("Hover: wrong definitions in a file with an error", "[ide][hover][effects]")
{
    CHECK(checkedHoverOf("import Tools\nignore Tools.n^", toolsWith("let n: i64 = 5\nlet mut n: i64 = 1\n"))
          == "let mut n : i64\n    get uses state");
    constexpr auto Job = std::string_view { "type Job = { run: i64 -> unit uses nett }\n" };
    CHECK(checkedHoverOf(std::string { Job } + "let f (j: Job) = j.ru^n 1\n")
          == "field Job.run : i64 -> unit\neffects not known");
    CHECK(checkedHoverOf("import Tools\nlet f (j: Tools.Job) = j.ru^n 1\n", toolsWith(Job))
          == "field Job.run : i64 -> unit\neffects not known");
    CHECK(checkedHoverOf("type Step = | Go of (i64 -> unit uses nett) | Stop\nlet s = G^o println\n")
          == "case Step.Go : (i64 -> unit) -> Step\neffects not known");
    CHECK(checkedHoverOf("let f x = x^ + 1\nignore (f 1)") == "x : i64");
    CHECK(checkedHoverOf("let f^ (g: i64 -> unit uses nett) = g 1\n").ends_with("\neffects not known"));
    CHECK(checkedHoverOf("let f^ (x: i64): unit\n    uses console, nett\n  = println x\nf 1")
          == "let f : (x: i64) -> unit uses console\nmay have further effects");
}

TEST_CASE("Hover: a function in a block of a script", "[ide][hover][effects]")
{
    CHECK(checkedHoverOf("if true then\n    let twice (x: i64) = x * 2\n    ignore (twi^ce 1)\n")
          == "twice : (x: i64) -> i64");
}

namespace
{
/// @return A script with `uses none` at each function that has no `uses`, also at local ones.
[[nodiscard]] std::string claimingNothing(std::string_view source)
{
    auto workspace = Workspace {};
    auto const analysis = workspace.analyzer().analyze("/p/t.endo", std::string { source });
    auto const places = EffectPlaces { analysis.tree(), endo::typedtree::FileKind::Script };
    auto claims = std::vector<Diagnostic> {};
    for (auto const& definition: places.definitions())
    {
        auto const& binding = *definition.binding;
        if (binding.parameters.empty() || binding.clauses.uses)
            continue;
        auto place = binding.equals;
        place.endLine = place.line;
        place.endColumn = place.column;
        auto const text = std::format("\n{}uses none ", std::string(definition.column + 3, ' '));
        claims.push_back({ .fix = { { .range = place, .text = text } } });
    }
    return applyFixes(source, claims);
}
} // namespace

TEST_CASE("Hover: the names of the test programs", "[ide][hover][effects]")
{
    auto count = 0;
    auto undeclared = 0;
    for (auto const& program: syntax::testing::corpus(ENDO_STRICT_TESTS_DIR))
        // As a script, as a module, and as a script where every function claims that it does nothing.
        for (auto const& [path, isClaiming]: { std::pair { "/p/t.endo", false },
                                               std::pair { "/p/Tools.endo", false },
                                               std::pair { "/p/t.endo", true } })
        {
            auto workspace = Workspace { {}, EffectChecks::On };
            auto const analysis = workspace.analyzer().analyze(
                path, isClaiming ? claimingNothing(program.source) : program.source);
            auto const& file = analysis.typed();
            for (auto const& symbol: analysis.symbols())
            {
                auto const* const own = symbol.target ? std::get_if<TopLevelRef>(&*symbol.target) : nullptr;
                if (own == nullptr || !symbol.definition)
                    continue;
                auto const hover = hoverAt(analysis, startOf(symbol.definition->range));
                REQUIRE(hover.has_value());
                if (std::ranges::any_of(hover->remarks,
                                        [](auto const& each) { return each.starts_with("not declared: "); }))
                    ++undeclared;
                if (!hover->remarks.empty())
                    continue;
                INFO(program.name << ": " << hover->signature);
                auto const& binding = file.resolved.bindings.at(std::to_underlying(own->binding));
                if (!file.effects)
                {
                    // Without a remark, it has to be a value.
                    CHECK((symbol.kind == SymbolKind::Value || hover->signature.contains("uses")));
                    continue;
                }
                auto const body = file.effects->bodies.find(binding.node);
                if (body == file.effects->bodies.end())
                    continue;
                ++count;
                auto shown = endo::typedtree::EffectSet {};
                for (auto const& info: endo::typedtree::EffectInfos)
                    if (hover->signature.contains(info.name))
                        shown = shown | shownAs(info, hover->signature);
                auto const done = body->second.effects.own | body->second.complete;
                CHECK(done.isSubsetOf(endo::typedtree::withImplied(shown)));
            }
        }
    INFO(count << ", " << undeclared);
    CHECK(count > 400);
    CHECK(undeclared > 20);
}

TEST_CASE("Hover: the functions of the test programs, local ones too, and who calls them",
          "[ide][hover][effects]")
{
    auto const isAboutEffects = [](std::string const& remark) {
        return remark.starts_with("not declared: ") || remark == "effects not known"
               || remark == "may have further effects";
    };
    auto const isDeclaredWrong = [](std::string const& remark) {
        return remark.starts_with("not declared: ");
    };
    auto locals = 0;
    auto calls = 0;
    for (auto const& program: syntax::testing::corpus(ENDO_STRICT_TESTS_DIR))
        for (auto const isClaiming: { false, true })
        {
            auto workspace = Workspace { {}, EffectChecks::On };
            auto const analysis = workspace.analyzer().analyze(
                "/p/t.endo", isClaiming ? claimingNothing(program.source) : program.source);
            auto const& effects = analysis.typed().effects;
            if (!effects)
                continue;
            auto const places = EffectPlaces { analysis.tree(), endo::typedtree::FileKind::Script };
            // The innermost function around a place.
            auto const around = [&](SourceRange const& range) {
                auto const* found = static_cast<EffectDefinition const*>(nullptr);
                for (auto const& each: places.definitions())
                    if (!each.binding->parameters.empty()
                        && startOf(each.binding->body->range) <= startOf(range)
                        && endOf(range) <= endOf(each.binding->body->range))
                        found = &each;
                return found;
            };
            for (auto const& definition: places.definitions())
            {
                auto const& target = *definition.binding->target;
                auto const body = effects->bodies.find(target.id);
                auto const hover = hoverAt(analysis, startOf(target.range));
                auto const* const name = analysis.nameAt(startOf(target.range));
                if (body == effects->bodies.end() || !hover || name == nullptr)
                    continue;
                INFO(program.name << ": " << hover->signature);
                auto const isLocal = name->symbol->kind == SymbolKind::Local;
                locals += isLocal ? 1 : 0;
                if (std::ranges::none_of(hover->remarks, isAboutEffects))
                {
                    auto shown = endo::typedtree::EffectSet {};
                    for (auto const& info: endo::typedtree::EffectInfos)
                        if (hover->signature.contains(info.name))
                            shown = shown | shownAs(info, hover->signature);
                    auto const done = body->second.effects.own | body->second.complete;
                    CHECK(done.isSubsetOf(endo::typedtree::withImplied(shown)));
                    CHECK_FALSE((isLocal && body->second.hasOthers));
                }
                // What a local one leaves open can be up to a parameter of the function around it.
                auto const isWrong = isLocal ? std::ranges::any_of(hover->remarks, isDeclaredWrong)
                                             : std::ranges::any_of(hover->remarks, isAboutEffects);
                if (!isWrong)
                    continue;
                for (auto const& use: name->symbol->uses)
                    if (auto const* const caller = around(use); caller != nullptr && caller != &definition)
                    {
                        auto const other = hoverAt(analysis, startOf(caller->binding->target->range));
                        REQUIRE(other.has_value());
                        INFO("used by " << other->signature);
                        CHECK(std::ranges::any_of(other->remarks, isAboutEffects));
                        ++calls;
                    }
            }
        }
    INFO(locals << ", " << calls);
    CHECK(locals > 20);
    CHECK(calls > 3);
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
