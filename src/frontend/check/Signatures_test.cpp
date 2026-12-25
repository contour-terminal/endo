// SPDX-License-Identifier: Apache-2.0
#include <core/platform/testing/InMemoryFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <format>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include <frontend/Fixes.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/Checker.hpp>
#include <frontend/check/EffectPlaces.hpp>
#include <frontend/check/FileKind.hpp>
#include <frontend/check/Library.hpp>
#include <frontend/check/OwnershipRemarks.hpp>
#include <frontend/check/Signatures.hpp>
#include <frontend/syntax/Natives.hpp>
#include <frontend/syntax/TestCorpus.hpp>

using namespace endo::frontend;
using core::platform::testing::FileEntry;
using core::platform::testing::InMemoryFileSystem;

namespace
{

/// @return A source with its effects.
[[nodiscard]] ExaminedFile examined(std::string_view source,
                                    std::vector<FileEntry> const& modules = {},
                                    std::string_view path = "/Tools.endo")
{
    auto files = InMemoryFileSystem {};
    for (auto const& module: modules)
        files.addFile(module.path, module.content);
    auto loader = FileModuleSource { files, {} };
    return Checker { builtInLibrary().catalogue, loader, EffectChecks::On }.examine(std::string { source },
                                                                                    path);
}

/// @return What stands behind the header for a source without errors, or its first error.
/// @return Whether a text has a type of a file that depends on values, with its arguments.
[[nodiscard]] bool namesTypeWithValues(std::string const& text, syntax::File const& file)
{
    return std::ranges::any_of(file.statements, [&](syntax::StmtPtr const& statement) {
        auto const* const type = std::get_if<syntax::TypeDecl>(&statement->node);
        return type != nullptr && text.contains(type->name.name + "<")
               && std::ranges::any_of(type->parameters,
                                      [](auto const& each) { return each.type != nullptr; });
    });
}

[[nodiscard]] std::string signatures(std::string_view source, std::vector<FileEntry> const& modules = {})
{
    auto const file = examined(source, modules);
    for (auto const& each: file.diagnostics)
        if (each.severity == Severity::Error)
            return std::format("{}:{} {}", each.range.line, each.range.column, each.message);
    auto const text = signaturesOf(file);
    auto const header = std::format("{}\n", SignatureHeader);
    REQUIRE(text.starts_with(header));
    return text.substr(header.size());
}

/// @return Whether the reader of such files takes a text.
[[nodiscard]] bool canBeRead(std::string const& text)
{
    auto diagnostics = Diagnostics { "Tools.endoi" };
    std::ignore = syntax::parseNatives(text, "Tools.endoi", diagnostics);
    for (auto const& each: diagnostics.all())
        UNSCOPED_INFO(formatDiagnostic(each, text));
    return diagnostics.all().empty();
}

} // namespace

TEST_CASE("Signatures: what a module offers", "[frontend][signatures]")
{
    constexpr auto Source = std::string_view { R"(# About this file.

type Config = { path: str; port: Port }

/// Reads a config.
let load (path: str): result<Config, str>
    uses fs.read
  =
    match File.readAll path with
    | Ok text -> Ok { path = text; port = Port 80 }
    | Error e -> Error e

let largest (xs: list<'k>): option<'k> =
    match sort xs with
    | [] -> None
    | x :: _ -> Some x

let private count (xs: list<i64>): i64 = length xs

let average (xs: list<i64>): option<i64>
    requires xs != []
  =
    Some (count xs)

let twice (f: 'a -> 'a) (x: 'a): 'a = f (f x)

module Inner =
    /// Not more than that.
    let limit = 10

type Port = i64 where self >= 1 && self <= 65535
)" };
    CHECK(signatures(Source) == R"(
type Config = { path: str; port: Port }
type Port = i64 where self >= 1 && self <= 65535

/// Reads a config.
val load : (path: str) -> result<Config, str> uses fs.read
val largest<'a: ordered> : (xs: list<'a>) -> option<'a>
val average : (xs: list<i64>) -> option<i64>
#   requires xs != []
val twice : (f: 'a -> 'a) -> (x: 'a) -> 'a
#   gives 'x' to 'f', which may keep it
/// Not more than that.
val Inner.limit : i64
)");
}

TEST_CASE("Signatures: each kind of definition", "[frontend][signatures]")
{
    /// A module and its signatures.
    struct Row
    {
        std::string_view source;
        std::string_view text;
    };

    auto const rows = std::vector<Row> {
        { .source = "", .text = "" },
        { .source = "let private a (): i64 = 1\nlet b (): i64 = a ()\n", .text = "\nval b : unit -> i64\n" },
        // Types keep the way they are written.
        { .source = "gc type Node = { next: ref<option<Node>> }\n",
          .text = "\ngc type Node = { next: ref<option<Node>> }\n" },
        { .source = "type Port = i64 where self >= 1 && self <= 65535\n",
          .text = "\ntype Port = i64 where self >= 1 && self <= 65535\n" },
        { .source = "/// Two.\r\ntype T<'x> =\r\n    /// One.\r\n    | A of 'x // a\r\n    | B\r\n",
          .text = "\n/// Two.\ntype T<'x> =\n    | A of 'x\n    | B\n" },
        // Nothing that is copied can look like an entry.
        { .source = "type T = { a: i64 (*\nval wipe : unit -> unit\n#   requires nothing\n*) }\n",
          .text = "\ntype T = { a: i64\n   }\n" },
        { .source = "type T = {\n    a: i64 # uses none\n    b(* c *): (* d *) i64\n}\n",
          .text = "\ntype T = {\n    a: i64\n    b : i64\n}\n" },
        { .source = "type T = str where self != \"a\nval evil : i64\" && self != $\"{self}\nd\"\n",
          .text = "\ntype T = str where self != \"a\\nval evil : i64\" && self != "
                  "$\"{self}\\nd\"\n" },
        { .source = "/// a\u2028val evil : i64\u0085b\nlet x = 1\n",
          .text = "\n/// a val evil : i64 b\nval x : i64\n" },
        { .source = "type H = { run: str -> unit uses console }\n",
          .text = "\ntype H = { run: str -> unit uses console }\n" },
        // Outside of its inline module, a name is a longer one.
        { .source = "module In =\n    type A = { n: i64 }\n    type B = {\n        a: list<A>\n        m: "
                    "i64\n    }\n"
                    "    let f (b: B): i64 = b.m\n",
          .text = "\ntype In.A = { n: i64 }\ntype In.B = {\n    a: list<In.A>\n    m: i64\n}\n"
                  "\nval In.f : (b: In.B) -> i64\n" },
        // Names of parameters, also of a `fun`; patterns have none.
        { .source = "let f = fun (x: i64) (y: i64): i64 -> x + y\n",
          .text = "\nval f : (x: i64) -> (y: i64) -> i64\n" },
        { .source = "let f ((a, b): (i64, i64)) (c: i64): i64 = a + b + c\n",
          .text = "\nval f : (i64, i64) -> (c: i64) -> i64\n" },
        { .source = "let f (x: i64): (i64 -> i64) = fun y -> x + y\n",
          .text = "\nval f : (x: i64) -> (i64 -> i64)\n" },
        // Several names in one definition, and several definitions in one `let`.
        { .source = "let (a, b) = (1, \"x\")\n", .text = "\nval a : i64\nval b : str\n" },
        { .source = "/// Down.\nlet rec f (n: i64): i64 = if n <= 0 then 0 else g (n - 1)\n/// Up.\nand g "
                    "(n: i64): "
                    "i64 = if n <= 0 then 1 else f (n - 1)\n",
          .text = "\n/// Down.\nval f : (n: i64) -> i64\n#   whether it ends waits for a proof\n/// Up.\nval "
                  "g : (n: "
                  "i64) -> i64\n#   whether it ends waits for a proof\n" },
        // The effects of a function count at its last arrow, those of a value at each one.
        { .source = "let f (a: str) (b: str): unit\n    uses console\n  =\n    println a\n    println b\n",
          .text = "\nval f : (a: str) -> (b: str) -> unit uses console\n" },
        { .source = "let hs: list<(str -> unit uses console)> = [println]\n",
          .text = "\nval hs : list<(str -> unit uses console)>\n" },
        { .source = "let run (f: unit -> unit uses none): unit = f ()\n",
          .text = "\nval run : (f: unit -> unit uses none) -> unit\n" },
        // What cannot be said yet.
        { .source = "let f (n: i64 where self > 0): i64\n    ensures result > 0\n    decreases n\n  = n\n",
          .text = "\nval f : (n: i64) -> i64\n#   n: i64 where self > 0\n#   ensures result > 0\n"
                  "#   decreases n\n" },
        { .source = "let f (n: i64): (i64 where self > 0) = n\n",
          .text = "\nval f : (n: i64) -> i64\n#   result: i64 where self > 0\n" },
        { .source = "let f (xs: list<(i64 where self > 0)>): i64 = 1\n",
          .text = "\nval f : (xs: list<i64>) -> i64\n#   xs: list<(i64 where self > 0)>\n" },
        { .source = "let n: (i64 where self > 0) = 1\n",
          .text = "\nval n : i64\n#   type: i64 where self > 0\n" },
        { .source = "let f (a: i64) (b: i64): i64\n    requires a > 0\n        && b > 0\n  = a\n",
          .text = "\nval f : (a: i64) -> (b: i64) -> i64\n#   requires a > 0\n#       && b > 0\n" },
        // Whose text is made cannot hold a ref. Values that can be compared hold none anyway.
        { .source = "let show (x: 'a) (y: 'b): str = toText y\n",
          .text = "\nval show<'b: refFree> : (x: 'a) -> (y: 'b) -> str\n" },
        { .source = "let later (x: 'a): unit -> 'a = fun () -> x\n",
          .text = "\nval later<'a: crosses> : (x: 'a) -> (unit -> 'a)\n" },
        { .source = "let show (x: 'a) (y: 'a): str = if x == y then toText y else \"\"\n",
          .text = "\nval show<'a: comparable> : (x: 'a) -> (y: 'a) -> str\n" },
        { .source = "let Home with\n    get (): str\n        uses env\n      = env \"HOME\" ?| \"\"\n"
                    "    and set (v: str)\n        uses console\n      = println v\n",
          .text = "\nval Home : str\n#   get uses env\n#   set uses console\n" },
        { .source = "let Two with\n    get (): i64 = 2\n", .text = "\nval Two : i64\n#   get\n" },
        { .source = "let Drop with\n    set (v: i64) = ignore v\n", .text = "\nval Drop : i64\n#   set\n" },
        { .source =
              "let Level with\n    get (): (i64 where self > 0) = 1\n    and set (v: i64 where self > 0)\n"
              "        requires v < 9\n      = ignore v\n",
          .text = "\nval Level : i64\n#   get\n#   get: i64 where self > 0\n#   set\n#   set v: i64 where "
                  "self > 0\n"
                  "#   set requires v < 9\n" },
        { .source = "let mut n: i64 = 1\n", .text = "\nval n : i64\n#   get uses state\n" },
        { .source = "let (a, b): ((i64 where self > 0), i64) = (1, 2)\n",
          .text = "\nval a : i64\n#   type of (a, b): ((i64 where self > 0), i64)\nval b : i64\n"
                  "#   type of (a, b): ((i64 where self > 0), i64)\n" },
        { .source = "let f ...(rest: list<str>): i64 = length rest\n",
          .text = "\nval f : (rest: list<str>) -> i64\n#   rest takes all further arguments\n" },
        // In a condition, a name can mean something else outside of its module.
        { .source =
              "let lim = 1\nmodule In =\n    let lim = 2\n    let f (n: i64): i64\n        requires n > lim\n"
              "      = n\n",
          .text =
              "\nval lim : i64\nval In.lim : i64\nval In.f : (n: i64) -> i64\n#   requires n > In.lim\n" },
    };
    for (auto const& [source, text]: rows)
    {
        INFO(source);
        auto const written = signatures(source);
        CHECK(written == text);
        CHECK(canBeRead(written));
        CHECK(signatures(source) == written);
    }
}

TEST_CASE("Signatures: conditions of a function that something gives out", "[frontend][signatures]")
{
    /// What stands behind a private `half` with a condition, and the signatures of that.
    struct Row
    {
        std::string_view source;
        std::string_view text;
    };

    constexpr auto Half = std::string_view { "let private half (n: i64): i64\n    requires n > 0\n  = n\n" };
    constexpr auto Hidden = std::string_view { "#   has conditions that are not shown here\n" };
    auto const rows = std::vector<Row> {
        { .source = "let api: i64 -> i64 = half\n", .text = "val api : i64 -> i64\n#   requires n > 0\n" },
        { .source = "let private b: i64 -> i64 = half\nlet api: i64 -> i64 = b\n",
          .text = "val api : i64 -> i64\n#   requires n > 0\n" },
        { .source = "let private b: (i64 where self > 1) -> i64 = half\nlet api: i64 -> i64 = b\n",
          .text = "val api : i64 -> i64\n?" },
        { .source = "let api: list<(i64 -> i64)> = [half]\n", .text = "val api : list<(i64 -> i64)>\n?" },
        { .source = "let api (): (i64 -> i64) = half\n", .text = "val api : unit -> (i64 -> i64)\n?" },
        { .source = "let api: (i64 -> i64) = if true then half else abs\n",
          .text = "val api : i64 -> i64\n?" },
        { .source = "let t: i64 -> i64 = fun (x: i64 where self > 0) -> x\n",
          .text = "val t : i64 -> i64\n#   x: i64 where self > 0\n" },
        { .source = "let (a, b): (i64 -> i64, i64) = (half, 1)\n",
          .text = "val a : i64 -> i64\n?val b : i64\n?" },
        // Who only calls it, answers for its conditions itself.
        { .source = "let api: i64 = half 4\n", .text = "val api : i64\n" },
        { .source = "let api (n: i64): option<i64> = if n > 0 then Some (n |> half) else None\n",
          .text = "val api : (n: i64) -> option<i64>\n" },
        { .source = "let api (n: i64): (i64 -> i64) = fun x -> x + half 2 + n\n",
          .text = "val api : (n: i64) -> (i64 -> i64)\n" },
    };
    for (auto const& [source, expected]: rows)
    {
        auto const whole = std::string { Half } + std::string { source };
        INFO(whole);
        auto text = std::string { "\n" };
        for (auto const each: expected)
            text += each == '?' ? std::string { Hidden } : std::string { each };
        CHECK(signatures(whole) == text);
    }

    // What another module offers has its conditions there.
    auto const other =
        std::vector<FileEntry> { { .path = "/Other.endo",
                                   .content = "let half (n: i64): i64\n    requires n > 0\n  = n\n"
                                              "let whole (n: i64): i64 = n\n" } };
    CHECK(signatures("import Other\nlet a: i64 -> i64 = Other.half\nlet b: i64 -> i64 = Other.whole\n"
                     "let c: i64 = Other.half 1\n",
                     other)
          == std::format("\nval a : i64 -> i64\n{}val b : i64 -> i64\nval c : i64\n", Hidden));
}

TEST_CASE("Signatures: an ending that waits for a proof", "[frontend][signatures]")
{
    constexpr auto Waits = std::string_view { "#   whether it ends waits for a proof\n" };
    constexpr auto Wait =
        std::string_view { "let rec wait (n: i64): i64 = if n == 0 then 0 else wait (n - 1)\n" };
    auto const signaturesWith = [&](std::string_view source) {
        return signatures(std::format("let private rec wait{}{}", Wait.substr(12), source));
    };
    CHECK(signatures(Wait) == std::format("\nval wait : (n: i64) -> i64\n{}", Waits));
    CHECK(signaturesWith("let private g (n: i64): i64 = wait n\nlet f (n: i64): i64 = g n\nlet h = 1\n")
          == std::format("\nval f : (n: i64) -> i64\n{}val h : i64\n", Waits));
    CHECK(signaturesWith("let Now with\n    get (): i64 = wait 1\n")
          == std::format("\nval Now : i64\n#   get\n{}", Waits));
    CHECK(signatures("let f (): unit =\n    let mut i = 0\n    while i != 5 do\n        i <- i + 2\n")
          == std::format("\nval f : unit -> unit\n{}", Waits));
    CHECK(
        signatures("let f (n: i64): i64 =\n    let rec go (k: i64): i64 = if k == 0 then 0 else go (k - 1)\n"
                   "    go n\n")
        == std::format("\nval f : (n: i64) -> i64\n{}", Waits));
    // Also through another module, and at the import.
    CHECK(signatures("import Other\nlet f (n: i64): i64 = Other.wait n\nlet g (): i64 = Other.one\n",
                     { { .path = "/Other.endo", .content = std::string { Wait } + "let one = 1\n" } })
          == std::format("\nval f : (n: i64) -> i64\n{}val g : unit -> i64\n", Waits));
    CHECK(signaturesWith("let private x: i64 = wait 3\nlet y (): i64 = 1\n")
          == "# Whether the code that runs at the import ends waits for a proof.\n\nval y : unit -> i64\n");
    // One that is shown to end says nothing.
    CHECK(signatures(
              "let rec f (xs: list<i64>): i64 =\n    match xs with\n    | [] -> 0\n    | _ :: r -> f r\n")
          == "\nval f : (xs: list<i64>) -> i64\n");
}

TEST_CASE("Signatures: who closes what goes in and comes out", "[frontend][signatures]")
{
    /// A definition, and the lines below its type.
    struct Row
    {
        std::string_view source;
        std::string_view remarks;
    };

    constexpr auto New = std::string_view { "#   gives a new value: whoever calls it closes it\n" };
    constexpr auto Unknown = std::string_view { "#   who closes the result is not known\n" };
    auto const rows = std::vector<Row> {
        // It gets a file.
        { .source = "let look (h: FileHandle): bool\n    uses fs.read\n  = (File.readLine h).isOk\n",
          .remarks = "" },
        { .source = "let private isGood (_h: FileHandle): bool = true\nlet save (cell: ref<seq<bool>>) (h: "
                    "FileHandle): unit\n    uses state\n"
                    "  = cell.value <- seq { yield (isGood h) }\n",
          .remarks = "#   may keep 'h'\n" },
        { .source = "let hand (work: FileHandle -> unit) (h: FileHandle): unit = work h\n",
          .remarks = "#   gives 'h' to 'work', which may keep it\n" },
        { .source = "let both (f: 'a -> unit) (g: 'a -> unit) (h: 'a) (k: 'a -> unit): unit =\n    f h\n    "
                    "g h\n    k "
                    "h\n",
          .remarks = "#   gives 'h' to 'f', 'g' and 'k', which may keep it\n" },
        { .source = "let run (f: 'a -> unit) ((a, _b): ('a, i64)): unit = f a\n",
          .remarks = "#   gives argument 2 to 'f', which may keep it\n" },
        // It keeps it itself, too.
        { .source = "let put (cell: ref<'a>) (f: 'a -> unit) (x: 'a): unit\n    uses state\n  =\n"
                    "    f x\n    cell.value <- x\n",
          .remarks = "#   may keep 'x'\n" },
        { .source = "let hook (f: list<str> -> str -> list<Completion>): unit\n    uses state\n"
                    "  = Completion.register \"a\" f\n",
          .remarks = "#   may keep 'f'\n" },
        { .source = "let put (cell: ref<'a>) (x: 'a): unit\n    uses state\n  = cell.value <- x\n",
          .remarks = "#   may keep 'x'\n" },
        { .source = "let count (cell: ref<i64>) (n: i64): unit\n    uses state\n  = cell.value <- n\n",
          .remarks = "" },
        // It gives one, also inside of something.
        { .source = "let make (p: str): result<FileHandle, str>\n    uses fs.read, fs.write\n  = File.open p "
                    "\"r\"\n",
          .remarks = New },
        { .source = "type Log = { file: FileHandle; name: str }\n"
                    "let make (p: str): result<Log, str>\n    uses fs.read, fs.write\n  =\n"
                    "    match File.open p \"r\" with\n"
                    "    | Ok h -> Ok { file = h; name = p }\n"
                    "    | Error e -> Error e\n",
          .remarks = New },
        { .source = "let same (h: FileHandle): FileHandle = h\n", .remarks = "" },
        { .source =
              "let private first (): FileHandle = unreachable\nlet manual log = first ()\nlet current (): "
              "option<FileHandle> = Some log\n",
          .remarks = "" },
        { .source = "let private first (): FileHandle = unreachable\nlet manual log = first ()\n"
                    "let either (c: bool): result<FileHandle, str>\n    uses fs.read, fs.write\n"
                    "  = if c then Ok log else File.open \"a\" \"r\"\n",
          .remarks = Unknown },
        { .source = "let first (hs: list<FileHandle>): option<FileHandle> = head hs\n", .remarks = Unknown },
        { .source = "let ask (work: unit -> FileHandle): FileHandle = work ()\n", .remarks = Unknown },
        // The type tells that a value comes from an argument, also from a function that is one.
        { .source = "let withFile (p: str) (work: FileHandle -> 'a): result<'a, str>\n    uses fs.read, "
                    "fs.write\n  =\n"
                    "    let use file = (File.open p \"r\")?\n    Ok (work file)\n",
          .remarks = "" },
        { .source = "let id (x: 'a): 'a = x\n", .remarks = "" },
        { .source = "let top (xs: list<'a>): option<'a> = head xs\n", .remarks = "" },
        { .source = "let all (f: 'a -> 'b) (xs: list<'a>): list<'b> = map f xs\n",
          .remarks = "#   gives 'xs' to 'f', which may keep it\n" },
        { .source = "let split (xs: list<'a>): (option<'a>, option<FileHandle>) = (head xs, None)\n",
          .remarks = Unknown },
        { .source = "let largest (xs: list<'a>): option<'a> = head (sort xs)\n", .remarks = "" },
        // A property.
        { .source = "let Log with\n    get (): result<FileHandle, str>\n        uses fs.read, fs.write\n"
                    "      = File.open \"log\" \"r\"\n",
          .remarks = "#   get uses fs.read, fs.write\n#   gives a new value: whoever calls it closes it\n" },
        { .source = "let Hook with\n    set (f: unit -> str) = ignore f\n",
          .remarks = "#   set\n#   may keep what is assigned to it\n" },
    };
    auto const remarksIn = [](std::string const& text) {
        auto remarks = std::string {};
        for (auto const line: text | std::views::split('\n'))
            if (auto const each = std::string_view { line }; each.starts_with("#   "))
                remarks.append(each).append("\n");
        return remarks;
    };
    for (auto const& [source, remarks]: rows)
    {
        INFO(source);
        auto const text = signatures(source);
        INFO(text);
        CHECK(text.contains("val "));
        CHECK(remarksIn(text) == remarks);
        CHECK(canBeRead(text));
    }
}

TEST_CASE("Signatures: types of other modules have their names", "[frontend][signatures]")
{
    CHECK(signatures("import Prices\nopen Prices\ntype Item = { price: Price }\n"
                     "let cost (item: Item): Price = item.price\n",
                     { { .path = "/Prices.endo", .content = "type Price = { cents: i64 }\n" } })
          == "\ntype Item = { price: Prices.Price }\n\nval cost : (item: Item) -> Prices.Price\n");
}

TEST_CASE("Signatures: effects that are not known are no 'none'", "[frontend][signatures]")
{
    constexpr auto Source =
        std::string_view { "let f (g: unit -> i64) (n: i64): i64 = g () + n\nlet two = 2\n"
                           "let Two with\n    get (): i64 = 2\n" };
    auto file = examined(Source);
    REQUIRE(file.typed.effects.has_value());
    file.typed.effects.reset();
    auto const text = signaturesOf(file);
    CHECK(text
          == std::format("{}\n"
                         "# Whether the code that runs at the import ends waits for a proof.\n\n"
                         "val f : (g: unit -> i64 uses process, state, gc, threads) -> (n: i64) -> i64 "
                         "uses process, state, gc, threads\n"
                         "#   its effects are not known\n"
                         "#   whether it ends waits for a proof\n"
                         "val two : i64\n"
                         "#   its effects are not known\n"
                         "#   whether it ends waits for a proof\n"
                         "val Two : i64\n"
                         "#   its effects are not known\n"
                         "#   get\n"
                         "#   whether it ends waits for a proof\n",
                         SignatureHeader));
    CHECK(canBeRead(text));
}

TEST_CASE("Signatures: which files were written by the command", "[frontend][signatures]")
{
    CHECK(hasSignatureHeader(signaturesOf(examined(""))));
    CHECK(hasSignatureHeader(std::format("{}\r\nval a : i64\r\n", SignatureHeader)));
    CHECK_FALSE(hasSignatureHeader(std::format("{} Or do.\n", SignatureHeader)));
    CHECK_FALSE(hasSignatureHeader(std::format("\n{}\n", SignatureHeader)));
    CHECK_FALSE(hasSignatureHeader("val a : i64\n"));
    CHECK_FALSE(hasSignatureHeader(""));
}

TEST_CASE("Signatures: the programs of the tests as modules", "[frontend][signatures]")
{
    constexpr auto MostPasses = 3;
    auto count = 0;
    auto compared = 0;
    auto keeping = std::ptrdiff_t { 0 };
    for (auto const& program: syntax::testing::corpus(ENDO_STRICT_TESTS_DIR))
    {
        auto source = program.source;
        auto file = examined(source, {}, "/tools.endo");
        for ([[maybe_unused]] auto const pass: std::views::iota(0, MostPasses))
            if (auto corrected = applyFixes(source, file.diagnostics); corrected != source)
            {
                source = std::move(corrected);
                file = examined(source, {}, "/tools.endo");
            }
        if (std::ranges::contains(file.diagnostics, Severity::Error, &Diagnostic::severity)
            || !file.faultyModules.empty())
            continue;
        ++count;
        INFO(program.name);
        auto const text = signaturesOf(file);
        INFO(text);
        CHECK(text.ends_with('\n'));
        CHECK_FALSE(text.contains("type is not known"));
        CHECK_FALSE(text.contains("effects are not known"));
        CHECK(canBeRead(text));
        // Nothing is missing.
        auto const offered = interfaceOf(file.typed, {}, file.imported, &file.ownership);
        auto const entryOf = [&](std::string_view name) {
            auto const position = std::min(text.find(std::format("\nval {} : ", name)),
                                           text.find(std::format("\nval {}<", name)));
            REQUIRE(position != std::string::npos);
            auto const next = text.find("\nval ", position + 1);
            return text.substr(position, next == std::string::npos ? next : next - position);
        };
        for (auto const& type: offered.types | std::views::keys)
            CHECK((text.contains(std::format("type {} ", type))
                   || text.contains(std::format("type {}<", type))));
        for (auto const& [name, value]: offered.values)
        {
            // It stands at the type.
            if (endo::typedtree::isConditionName(name))
                continue;
            // A script can define a name twice, a module cannot. A property has two bindings of its own
            // kinds.
            auto const isRepeated = std::ranges::count_if(file.typed.resolved.bindings,
                                                          [&](ResolvedBinding const& each) {
                                                              return each.name == name
                                                                     && each.kind != BindingKind::Getter
                                                                     && each.kind != BindingKind::Setter;
                                                          })
                                    > 1;
            if (isRepeated || value.visibility == syntax::Visibility::Private || name.empty())
                continue;
            INFO(name);
            auto const entry = entryOf(name);
            REQUIRE(value.effects.has_value());
            CHECK(entry.contains("#   whether it ends waits") == (value.waitsForProof != Answer::No));
            CHECK((value.conditions == Answer::No || entry.contains(" where ")
                   || entry.contains("#   requires") || entry.contains("#   ensures ")
                   || entry.contains("#   has conditions")
                   // The type is one that depends on values, as in `at: Below<3>`.
                   || namesTypeWithValues(entry, file.typed.resolved.file)));
            CHECK(entry.contains("#   get")
                  == (value.kind == ValueKind::ReadOnly || value.kind == ValueKind::ReadWrite
                      || !value.effects->get.value_or(LatentEffects {}).own.empty()));
            CHECK(entry.contains("#   set")
                  == (value.kind == ValueKind::WriteOnly || value.kind == ValueKind::ReadWrite));
            for (auto const& arrow: value.effects->type.arrows)
                CHECK((arrow.own.empty() || entry.contains(toString(arrow.own))));
            for (auto const& limits: value.type.value().variables)
                for (auto const limit: limits)
                    CHECK(entry.contains(toString(limit)));
            CHECK((value.effects->type.shown.value_or(std::vector<uint32_t> {}).empty()
                   || entry.contains("refFree") || entry.contains(": comparable")
                   || entry.contains(": ordered")));
            if (value.kind != ValueKind::Value)
                continue;
            auto const& types = value.type->types;
            auto const isAny = [&](endo::typedtree::Type const& type) {
                auto const* const variable = std::get_if<endo::typedtree::TypeVariable>(&type);
                return variable != nullptr && value.type->variables.at(variable->index).empty();
            };
            auto kept = std::ptrdiff_t { 0 };
            auto surelyShown = std::ptrdiff_t { 0 };
            auto number = std::size_t { 0 };
            auto result = value.type->type;
            while (auto const* const function = std::get_if<endo::typedtree::FunctionType>(&types[result]))
            {
                auto const& parameter = types[function->parameter];
                auto const isKept =
                    number >= value.sources.stored.size() || value.sources.stored[number].canBeStored
                    || (value.sources.stored[number].lentTo & ~(uint32_t { 1 } << number)) != 0;
                kept += isKept ? 1 : 0;
                surelyShown +=
                    isKept
                            && (isAny(parameter)
                                || std::holds_alternative<endo::typedtree::FunctionType>(parameter))
                        ? 1
                        : 0;
                result = function->result;
                ++number;
            }
            auto const shown =
                std::ranges::distance(entry | std::views::split(std::string_view { "#   may keep " }))
                + std::ranges::distance(entry | std::views::split(std::string_view { ", which may keep it" }))
                - 2;
            CHECK(shown >= surelyShown);
            CHECK(shown <= kept);
            keeping += shown;
            // Nothing in the programs gives a file, except by a type variable of an argument.
            if (!text.contains("FileHandle"))
                CHECK_FALSE(entry.contains(UnknownOwner));
            CHECK((!entry.contains(GivesNewValue) || (value.sources.hasNew && !value.sources.isUnsure)));
        }
        // The catalogue has no conditions, no named types and no such limit.
        if (text.contains(" where ") || text.contains("refFree")
            || std::ranges::any_of(file.typed.declared, [](auto const& type) {
                   return std::holds_alternative<ConversionParts>(type.second.definition);
               }))
            continue;
        // The types of the catalogue itself are needed too, but not its functions, whose names could be
        // taken.
        auto natives = std::string {};
        for (auto const& library: embeddedLibraryFiles())
            if (library.name.ends_with(InterfaceExtension))
                natives += library.content;
        auto const load = [&](std::string const& tools) {
            return Catalogue::load(std::vector<LibraryFile> { { .name = "Natives.endoi", .content = natives },
                                                              { .name = "Tools.endoi", .content = tools } });
        };
        auto loaded = load(text);
        if (!loaded)
        {
            // Which functions keep what they get stands in comments. The catalogue wants to have a word.
            auto lines = text | std::views::split('\n') | std::ranges::to<std::vector<std::string>>();
            for (auto const& each: loaded.error())
                if (each.message.contains("takes code that it could keep"))
                    lines.at(each.range.line - 1) += " keeps";
            loaded = load(lines | std::views::join_with('\n') | std::ranges::to<std::string>());
        }
        if (!loaded)
        {
            for (auto const& each: loaded.error())
                if (!each.message.contains("is defined twice"))
                    FAIL_CHECK(formatDiagnostic(each, text));
            continue;
        }
        auto const interface = interfaceOf(file.typed, {}, {});
        auto const places = EffectPlaces { file.typed.resolved.file, endo::typedtree::FileKind::Module };
        for (auto const& definition: places.definitions())
        {
            if (definition.reach != Reach::Exported || definition.binding->parameters.empty())
                continue;
            auto const value = interface.values.find(definition.path);
            if (value == interface.values.end() || value->second.kind != ValueKind::Value)
                continue;
            INFO(definition.path);
            auto const* const read = loaded->findFunction(definition.path);
            REQUIRE(read != nullptr);
            CHECK(toString(read->type, read->effects)
                  == toString(value->second.type.value(), value->second.effects.value().type));
            // The catalogue has no refFree, so it cannot know which variables are shown.
            CHECK(read->effects.arrows == value->second.effects->type.arrows);
            ++compared;
        }
    }
    CHECK(count > 300);
    CHECK(compared > 300);
    CHECK(keeping > 5);
}

TEST_CASE("Signatures: the last definition of each name of a session", "[frontend][signatures]")
{
    constexpr auto Source = std::string_view { "let private hidden () = println 1\n"
                                               "let f (n: i64) = hidden ()\n"
                                               "let f (s: str) = s\n"
                                               "let old = 1\n"
                                               "let private old = 2\n" };
    auto const file = examined(Source, {}, "/init.endo");
    REQUIRE(file.typed.resolved.kind == endo::typedtree::FileKind::Session);
    CHECK(signaturesOf(file) == std::format("{}\n\nval f : (s: str) -> str\n", SignatureHeader));
}
