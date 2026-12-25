// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/check/BuiltinSchemes.hpp>
#include <frontend/check/Library.hpp>
#include <frontend/check/TestEffects.hpp>

using namespace endo::frontend;
using namespace endo::frontend::testing;
using endo::typedtree::FileKind;

namespace
{

/// A source and the effects at the arrows of one of its definitions.
struct ArrowRow
{
    std::string_view source;
    std::string_view name;
    std::string_view arrows;
};

void checkArrows(std::vector<ArrowRow> const& rows)
{
    for (auto const& [source, name, arrows]: rows)
    {
        INFO(source);
        auto const file = analysed(source);
        CHECK(arrowsOf(file, name) == arrows);
        CHECK(mismatchesOf(file).empty());
    }
}

/// @return What the function `f` does itself, and the code at the top level.
[[nodiscard]] std::string both(std::string_view source, FileKind kind)
{
    INFO(source);
    auto const file = analysed(source, {}, kind);
    CHECK(file.effects.mismatches.empty());
    return textOf(file.effects.bodies.at(nodeOf(file, "f")).effects) + " | " + mainOf(file);
}

} // namespace

TEST_CASE("EffectWalkState: a ref that stays in its function is no effect", "[frontend][effects]")
{
    checkArrows({
        { .source = "let count (xs: list<i64>) =\n"
                    "    let n = ref 0\n"
                    "    xs |> each (fun x -> n <- n.value + x)\n"
                    "    n.value\n",
          .name = "count",
          .arrows = "none" },
        { .source = "let count (xs: list<i64>) =\n"
                    "    let n = ref 0\n"
                    "    let add x = n <- n.value + x\n"
                    "    xs |> each add\n"
                    "    n.value\n",
          .name = "count",
          .arrows = "none" },
        // The other effects stay.
        { .source = "let count (xs: list<i64>) =\n"
                    "    let n = ref 0\n"
                    "    xs |> each (fun x ->\n"
                    "        n.value <- n.value + x\n"
                    "        println x)\n"
                    "    n.value\n",
          .name = "count",
          .arrows = "console" },
        // That of a local function, called in another place.
        { .source = "let f () =\n"
                    "    let next () =\n"
                    "        let n = ref 0\n"
                    "        n <- 1\n"
                    "        n.value\n"
                    "    let l = lazy (next ())\n"
                    "    next () + force l\n",
          .name = "f",
          .arrows = "none" },
        { .source = "let f = fun (x: i64) ->\n"
                    "    let n = ref x\n"
                    "    n <- 1\n"
                    "    n.value\n",
          .name = "f",
          .arrows = "none" },
    });
}

TEST_CASE("EffectWalkState: a ref that others can reach is state", "[frontend][effects]")
{
    checkArrows({
        { .source = "let counter () =\n    let n = ref 0\n    fun () -> n <- n.value + 1\n",
          .name = "counter",
          .arrows = "state; state" },
        { .source = "let counter () =\n    let n = ref 0\n    let next () = n <- n.value + 1\n    next\n",
          .name = "counter",
          .arrows = "state; state" },
        { .source = "let counter () =\n    let n = ref 0\n    [(fun () -> n <- n.value + 1)]\n",
          .name = "counter",
          .arrows = "state; state" },
        { .source =
              "let id x = x\nlet counter () =\n    let n = ref 0\n    id (fun () -> n <- n.value + 1)\n",
          .name = "counter",
          .arrows = "state; state" },
        { .source = "type Box<'a> = { content: 'a }\n"
                    "let counter () =\n"
                    "    let n = ref 0\n"
                    "    { content = fun () -> n <- n.value + 1 }\n",
          .name = "counter",
          .arrows = "state; state" },
        { .source = "let later () =\n"
                    "    let n = ref 0\n"
                    "    seq { yield (fun () -> n <- n.value + 1) }\n",
          .name = "later",
          .arrows = "state; state" },
        { .source = "let bump (c: ref<i64>) = c <- c.value + 1\n", .name = "bump", .arrows = "state" },
        { .source = "let f () =\n    let r = ref 0\n    let same = r\n    same.value\n",
          .name = "f",
          .arrows = "state" },
        { .source = "let f () = [ref 1]\n", .name = "f", .arrows = "state" },
        { .source = "let f () =\n    let r = ref 1\n    r\n", .name = "f", .arrows = "state" },
        { .source = "let bump (c: ref<i64>) = c <- 1\nlet f () =\n    let r = ref 0\n    bump r\n",
          .name = "f",
          .arrows = "state" },
        { .source = "let fresh () = [1; 2] |> map ref\n", .name = "fresh", .arrows = "state" },
    });
    // The parameter of a parameter.
    auto const run = analysed("let run k =\n"
                              "    let n = ref 0\n"
                              "    k (fun () -> n <- n.value + 1)\n"
                              "let next = run (fun g -> g)\n");
    CHECK(textOf(run.effects.bodies.at(nodeOf(run, "run")).effects) == "state + 0");
    // A name of the function around the one that makes the ref.
    CHECK(arrowsOf(analysed("let f () =\n"
                            "    let mut act = fun () -> ()\n"
                            "    let set () =\n"
                            "        let n = ref 0\n"
                            "        act <- (fun () -> n <- n.value + 1)\n"
                            "    set ()\n"
                            "    act ()\n"),
                   "f")
          == "state");
    // A local function whose declaration hides what it does.
    auto const hidden = analysed("let counter () =\n"
                                 "    let n = ref 0\n"
                                 "    let next ()\n"
                                 "        uses none\n"
                                 "      = n <- n.value + 1\n"
                                 "    next\n");
    CHECK(textOf(hidden.effects.bodies.at(nodeOf(hidden, "counter")).effects) == "state");
}

TEST_CASE("EffectWalkState: a text of a ref reads it", "[frontend][effects]")
{
    checkArrows({
        { .source = "let f (r: ref<i64>) = $\"{r}\"\n", .name = "f", .arrows = "state" },
        { .source = "let f (r: ref<i64>) = toText r\n", .name = "f", .arrows = "state" },
        { .source = "let f (r: ref<i64>) = println r\n", .name = "f", .arrows = "console, state" },
        { .source = "let f (r: ref<i64>) = r |> toText\n", .name = "f", .arrows = "state" },
        { .source = "let f (r: ref<i64>) = toText (Some [(r, 1)])\n", .name = "f", .arrows = "state" },
        { .source = "type C = { n: ref<i64> }\nlet f (c: C) = toText c\n", .name = "f", .arrows = "state" },
        { .source = "type C =\n    | Empty\n    | Full of ref<i64>\nlet f (c: C) = $\"{c}\"\n",
          .name = "f",
          .arrows = "state" },
        { .source = "let f (rs: list<ref<i64>>) = rs |> map toText\n", .name = "f", .arrows = "state" },
        { .source = "let f (r: ref<i64>) = (toText >> trim) r\n", .name = "f", .arrows = "state" },
        // The type is known where the text is made, whatever way the function takes.
        { .source = "let apply g x = g x\nlet f (r: ref<i64>) = apply toText r\n",
          .name = "f",
          .arrows = "state" },
        { .source = "let f (r: ref<i64>) =\n    let show (x: ref<i64>) = $\"{x}\"\n    show r\n",
          .name = "f",
          .arrows = "state" },
        { .source = "let f () =\n    let n = ref 0\n    let show () = $\"{n}\"\n    show\n",
          .name = "f",
          .arrows = "state; state" },
        // Only its value, or no ref at all.
        { .source = "let f (n: i64) = $\"{n}\"\n", .name = "f", .arrows = "none" },
        { .source = "let f x = toText x\n", .name = "f", .arrows = "none" },
        { .source = "let show x = toText x\nlet f (n: i64) = show n\n", .name = "f", .arrows = "none" },
        { .source = "let f (n: i64) =\n    let r = ref n\n    $\"{r.value}\"\n",
          .name = "f",
          .arrows = "none" },
        // A function that makes no text of it does not look into it.
        { .source = "let same x = x\nlet f (r: ref<i64>) = same r\n", .name = "f", .arrows = "none" },
        { .source = "let f (rs: list<ref<i64>>) = length rs\n", .name = "f", .arrows = "none" },
        // The text of these does not look into them.
        { .source = "let f (g: unit -> ref<i64>) = $\"{g}\"\n", .name = "f", .arrows = "none; + 0" },
        { .source = "let f (l: lazy<ref<i64>>) = $\"{l}\"\n", .name = "f", .arrows = "none" },
    });
    CHECK(mismatchesOf(analysed("let total = ref 0\nlet l = lazy $\"{total}\"\n"))
          == "2:17 Lazy given state allowed none\n");
    // Of a type that is too deep to look at all of it, the answer is yes.
    CHECK(
        arrowsOf(
            analysed("type T<'a> = { next: option<T<list<'a>>>; value: 'a }\nlet f (t: T<i64>) = toText t\n"),
            "f")
        == "state");
}

TEST_CASE("EffectWalkText: what a function makes a text of cannot hold a ref", "[frontend][effects]")
{
    /// A source whose last line does something with a ref `r`, and its mismatches.
    struct Row
    {
        std::string_view source;
        std::string_view mismatches;
    };

    auto const rows = std::vector<Row> {
        { .source = "let show x = toText x\nlet f (r: ref<i64>) = show r\n",
          .mismatches = "2:28 Text taker show what r\n" },
        { .source = "let show x = $\"<{x}>\"\nlet f (r: ref<i64>) = r |> show\n",
          .mismatches = "2:23 Text taker show what r\n" },
        { .source = "let show x = println [x]\nlet f (r: ref<i64>) = show (Some r)\n",
          .mismatches = "2:28 Text taker show\n" },
        { .source = "type C = { n: ref<i64> }\nlet show x = toText x\nlet f (c: C) = show c\n",
          .mismatches = "3:21 Text taker show\n" },
        // Through another function, in whatever order they stand.
        { .source = "let show x = toText x\nlet label x = show x\nlet f (r: ref<i64>) = label r\n",
          .mismatches = "3:29 Text taker label what r\n" },
        { .source = "let rec a n x = if n == 0 then \"\" else b (n - 1) x\nand b n x = if n == 0 then toText "
                    "x else a "
                    "n x\n"
                    "let f (r: ref<i64>) = a 1 r\n",
          .mismatches = "3:27 Text taker a what r\n" },
        { .source =
              "let rec a = fun (n: i64) x -> (if n == 0 then \"\" else b (n - 1) x)\n"
              "and b = fun (n: i64) x -> (if n == 0 then toText x else a n x)\nlet f (r: ref<i64>) = a 1 r\n",
          .mismatches = "3:27 Text taker a what r\n" },
        // What it gives reads it later.
        { .source = "let later x = lazy (toText x)\nlet f (r: ref<i64>) = later r\n",
          .mismatches = "2:29 Text taker later what r\n" },
        { .source = "let later x = seq { yield (toText x) }\nlet f (r: ref<i64>) = later r\n",
          .mismatches = "2:29 Text taker later what r\n" },
        { .source = "type G = { get: unit -> str }\nlet later x = { get = fun () -> toText x }\n"
                    "let f (r: ref<i64>) = later r\n",
          .mismatches = "3:29 Text taker later what r\n" },
        // Given as a function, there is no argument to point at.
        { .source = "let show x = toText x\nlet f (r: ref<i64>) = map show [r]\n",
          .mismatches = "2:27 Text taker show\n" },
        { .source = "let show x = toText x\nlet apply g x = g x\nlet f (r: ref<i64>) = apply show r\n",
          .mismatches = "3:29 Text taker show\n" },
        { .source = "let show x = toText x\nlet f (r: ref<i64>) = (show >> trim) r\n",
          .mismatches = "2:24 Text taker show\n" },
        { .source = "let show x = toText x\nlet twice = show >> trim\nlet f (n: i64) = twice n\n" },
        { .source =
              "let show (a: str) x = a + toText x\nlet part x = show \"a\" x\nlet f (r: ref<i64>) = part r\n",
          .mismatches = "3:28 Text taker part what r\n" },
        { .source = "let show (a: str) x = a + toText x\nlet f (r: ref<i64>) =\n    let part = show \"a\"\n  "
                    "  part "
                    "r\n",
          .mismatches = "3:16 Text taker show\n" },
        // A record with a type parameter.
        { .source =
              "type Box<'a> = { value: 'a }\nlet show (b: Box<'a>) = toText b\nlet f (r: ref<i64>) = show { "
              "value = r }\n",
          .mismatches = "3:28 Text taker show\n" },
        { .source = "type Box<'a> = { value: 'a }\nlet show (b: Box<'a>) = toText b.value\nlet f (b: "
                    "Box<ref<i64>>) = "
                    "show b\n",
          .mismatches = "3:33 Text taker show\n" },
        // A local function.
        { .source = "let f (r: ref<i64>) =\n    let show x = toText x\n    show r\n",
          .mismatches = "3:10 Text taker show what r\n" },
        { .source = "let f y =\n    let show x = toText x\n    show y\nlet g (r: ref<i64>) = f r\n",
          .mismatches = "4:25 Text taker f what r\n" },
        { .source =
              "let f y =\n    let rec a n x = if n == 0 then \"\" else b (n - 1) x\n"
              "    and b n x = if n == 0 then toText x else a n x\n    a 1 y\nlet g (r: ref<i64>) = f r\n",
          .mismatches = "5:25 Text taker f what r\n" },
        // Only the variable of which a text is made.
        { .source = "let show x y = toText x\nlet f (r: ref<i64>) = show 1 r\n" },
        { .source = "let show x y = toText x\nlet f (r: ref<i64>) = show r 1\n",
          .mismatches = "2:28 Text taker show what r\n" },
        { .source = "let show x = toText x\nlet f (r: ref<i64>) = show r.value\n" },
        { .source = "let later x = lazy (toText x)\nlet f (n: i64) = later n\n" },
    };
    for (auto const& [source, mismatches]: rows)
    {
        INFO(source);
        auto const file = analysed(source);
        CHECK(mismatchesOf(file) == mismatches);
        CHECK(file.effects.notKnown.empty());
    }
}

TEST_CASE("EffectWalkText: a module says of what its functions make a text", "[frontend][effects]")
{
    auto const source =
        std::string { "let show (n: 'a) (x: 'b): str = toText x\nlet same (x: 'a): 'a = x\n" };
    auto exports = exportsOf({ { .name = "Tools", .source = source } });
    auto const tools = analysed(source, {}, FileKind::Module);
    CHECK(tools.effects.definitions.at(nodeOf(tools, "show")).shown == std::vector<uint32_t> { 1 });
    CHECK(tools.effects.definitions.at(nodeOf(tools, "same")).shown == std::vector<uint32_t> {});
    auto const mismatchesWith = [&](std::string_view code) {
        return mismatchesOf(analysed(std::format("import Tools\nlet f (r: ref<i64>) = {}\n", code), exports));
    };
    // As long as nothing is known about it, it may make a text of everything.
    CHECK(mismatchesWith("Tools.same r") == "2:34 Text taker same what r\n");

    auto interface = *exports.at("Tools");
    for (auto const* const name: { "show", "same" })
        interface.values.at(name).effects =
            ValueEffects { .type = tools.effects.definitions.at(nodeOf(tools, name)), .get = {}, .set = {} };
    exports.at("Tools") = std::make_shared<ModuleInterface>(std::move(interface));
    CHECK(mismatchesWith("Tools.same r").empty());
    CHECK(mismatchesWith("Tools.show r 1").empty());
    CHECK(mismatchesWith("Tools.show 1 r") == "2:36 Text taker show what r\n");
}

TEST_CASE("EffectWalkText: which functions of the catalogue make a text", "[frontend][effects]")
{
    // Those that take a value of any type. A new one belongs here, and into the table if it makes a text of
    // it.
    auto names = std::string {};
    for (auto const& function: Catalogue::builtIn().functions())
        if (function.isNative && std::ranges::any_of(function.type.variables, [](auto const& limits) {
                return limits.empty();
            }))
            names += std::format("{}{} ", function.name, makesText(function.name) ? "!" : "");
    CHECK(names
          == "Atomic.change Atomic.exchange Atomic.get Atomic.make Atomic.replace Atomic.set "
             "Buffer.append Buffer.free Buffer.itemAt Buffer.length Buffer.make "
             "Buffer.ofList Buffer.putAt "
             "Buffer.shorten Buffer.toList Lock.at Lock.change Lock.make Lock.read Prompt.get "
             "Prompt.set "
             "Prompt.show! Thread.both Thread.each Thread.map Thread.serve exit length print! println! "
             "time toText! turned ");

    // Those that are written in Endo make none.
    for (auto const& [name, file]: builtInLibrary().files)
    {
        auto const effects = inferEffects(file, {}, {}, builtInLibrary().catalogue, {});
        for (auto const& [node, scheme]: effects.definitions)
        {
            CHECK(scheme.shown == std::vector<uint32_t> {});
            // And none keeps one.
            CHECK(scheme.kept == std::vector<uint32_t> {});
        }
    }
}

TEST_CASE("EffectWalkState: a generic function cannot hide a ref in what it gives out", "[frontend][effects]")
{
    /// Definitions, what uses them with `r: ref<i64>`, and the mismatches without their places.
    struct Row
    {
        std::string_view definitions;
        std::string_view use;
        std::string_view mismatches;
    };

    auto const rows = std::vector<Row> {
        { .definitions = "let hide x (wrap: lazy<i64> -> 'b): 'b = wrap (lazy (snd (x, 1)))\n",
          .use = "hide r (fun l -> l)",
          .mismatches = "Kept taker hide what r\n" },
        { .definitions = "type Box = { get: lazy<i64> }\nlet box x = { get = lazy (snd (x, 1)) }\n",
          .use = "box r",
          .mismatches = "Kept taker box what r\n" },
        { .definitions = "let later x = fun () -> x\n",
          .use = "later r",
          .mismatches = "Kept taker later what r\n" },
        // Its text does not show the ref, but it keeps it.
        { .definitions = "let show x = $\"{lazy x}\"\n",
          .use = "show r",
          .mismatches = "Kept taker show what r\n" },
        { .definitions = "let count xs = lazy (length xs)\n",
          .use = "count [r]",
          .mismatches = "Kept taker count\n" },
        // Through other functions, whatever their order.
        { .definitions = "let later x = fun () -> x\nlet twice x = later x\n",
          .use = "twice r",
          .mismatches = "Kept taker twice what r\n" },
        { .definitions = "let later x =\n    let get () = x\n    fun () -> get ()\n",
          .use = "later r",
          .mismatches = "Kept taker later what r\n" },
        { .definitions = "let later x =\n    let give y = fun () -> y\n    give x\n",
          .use = "later r",
          .mismatches = "Kept taker later what r\n" },
        { .definitions = "let first x =\n    match x with\n    | Some y -> fun () -> Some y\n    | None -> "
                         "fun () -> None\n",
          .use = "first (Some r)",
          .mismatches = "Kept taker first\n" },
        { .definitions = "let once x = seq { yield (snd (x, 1)) }\n",
          .use = "once r",
          .mismatches = "Kept taker once what r\n" },
        // A partial application leaves the function.
        { .definitions = "let pair a b = (a, b)\nlet keep x = pair x\n",
          .use = "keep r",
          .mismatches = "Kept taker keep what r\n" },
        // A function that uses a ref.
        { .definitions = "let later x = fun () -> x\n",
          .use = "later (fun () -> r <- 1)",
          .mismatches = "Kept given state allowed process, gc, threads, shared 0 taker later\n" },
        // The function does not leave.
        { .definitions = "let all x ys = map (fun y -> (x, y)) ys\n", .use = "all r [1]", .mismatches = "" },
        { .definitions = "let pair a b = (a, b)\nlet all x ys = map (pair x) ys\n",
          .use = "all r [1]",
          .mismatches = "" },
        { .definitions = "let compose f g = fun x -> g (f x)\n",
          .use = "(r.value, compose (fun (n: i64) -> n + 1) (fun (n: i64) -> n * 2))",
          .mismatches = "" },
        { .definitions = "let later x = fun () -> x\nlet say (s: str) = println s\n",
          .use = "(r.value, later 1, later [1], later say)",
          .mismatches = "" },
    };
    auto const withoutPlaces = [](std::string const& text) {
        auto result = std::string {};
        for (auto const line: std::views::split(std::string_view { text }, '\n'))
            if (auto const each = std::string_view { line }; !each.empty())
                result += std::format("{}\n", each.substr(each.find(' ') + 1));
        return result;
    };
    for (auto const& row: rows)
    {
        auto const source = std::format("{}let probe (r: ref<i64>) = {}\n", row.definitions, row.use);
        INFO(source);
        CHECK(withoutPlaces(mismatchesOf(analysed(source))) == row.mismatches);
    }

    auto const file = analysed("let pair a b = (a, b)\nlet later (n: i64) x = fun () -> (n, x)\n");
    CHECK(file.effects.definitions.at(nodeOf(file, "pair")).kept == std::vector<uint32_t> {});
    CHECK(file.effects.definitions.at(nodeOf(file, "later")).kept == std::vector<uint32_t> { 0 });
}

TEST_CASE("EffectWalkState: nothing else looks into a ref", "[frontend][effects]")
{
    // Comparing and sorting needs types without refs.
    for (auto const* const code: { "let f (a: ref<i64>) (b: ref<i64>) = a == b\n",
                                   "let f (a: ref<i64>) (b: ref<i64>) = [a] != [b]\n",
                                   "let f (a: ref<i64>) (b: ref<i64>) = a < b\n",
                                   "type C = { n: ref<i64> }\nlet f (a: C) (b: C) = a == b\n",
                                   "let f (a: ref<i64>) = max a a\n",
                                   "let f (a: ref<i64>) = sort [a]\n",
                                   "let f (a: ref<i64>) = distinct [a]\n",
                                   "let f (a: ref<i64>) = groupBy (fun _ -> a) [1]\n" })
    {
        INFO(code);
        CHECK_FALSE(inferred(code).diagnostics.empty());
    }
}

TEST_CASE("EffectWalkState: a ref leaves in whatever holds the function", "[frontend][effects]")
{
    checkArrows({
        { .source = "type B<'a> = { v: 'a }\n"
                    "let keep (g: unit -> i64) = { v = g }\n"
                    "let f () =\n    let n = ref 0\n    keep (fun () -> n.value)\n",
          .name = "f",
          .arrows = "state; state" },
        { .source = "let f () =\n"
                    "    let n = ref 0\n"
                    "    let rec a = fun i -> (if i == 0 then 0 else b (i - 1))\n"
                    "    and b = fun i -> (if i == 0 then n.value else a (i - 1))\n"
                    "    a\n",
          .name = "f",
          .arrows = "state; state" },
    });
    auto const file = analysed("type W<'a> = (list<'a>) where true\n"
                               "let f (): W<list<(unit -> unit)>> =\n"
                               "    let n = ref 0\n"
                               "    W [[fun () -> n <- 1]]\n");
    CHECK(arrowsOf(file, "f") == "state; none");
    REQUIRE(file.effects.mismatches.size() == 1);
    CHECK(toString(file.effects.mismatches.front().given) == "state");
    CHECK(file.effects.mismatches.front().kind == EffectMismatch::Kind::Written);
}

TEST_CASE("EffectWalkState: a field has to say that it changes a ref", "[frontend][effects]")
{
    constexpr auto Make = std::string_view { "let make () =\n"
                                             "    let n = ref 0\n"
                                             "    let step () =\n"
                                             "        n <- n.value + 1\n"
                                             "        n.value\n"
                                             "    { next = step }\n" };
    auto const stated = analysed(std::format("type Counter = {{ next: unit -> i64 uses state }}\n{}", Make));
    CHECK(arrowsOf(stated, "make") == "state");
    CHECK(mismatchesOf(stated).empty());
    auto const missing = analysed(std::format("type Counter = {{ next: unit -> i64 }}\n{}", Make));
    CHECK(arrowsOf(missing, "make") == "state");
    CHECK(mismatchesOf(missing) == "7:14 Field given state allowed none taker next\n");
}

TEST_CASE("EffectWalkState: a function that keeps a ref has the effect state", "[frontend][effects]")
{
    auto const account = std::string { "type Account = { owner: str; balance: ref<i64> }\n" };
    auto const onAccount = [&](std::string_view rest) {
        return account + std::string { rest };
    };
    auto const inner = onAccount("let f (a: Account) = fun () -> a.owner\n");
    auto const each = onAccount("let f (a: Account) = [1; 2] |> each (fun i -> println (i, a.owner))\n");
    auto const field = onAccount("let f (a: Account) = println a.owner\n");
    auto const topLevel = onAccount("let acct = { owner = \"a\"; balance = ref 1 }\nlet f () = acct.owner\n");
    checkArrows({
        { .source = "let f (r: ref<i64>) = fun () -> snd (r, 1)\n", .name = "f", .arrows = "none; state" },
        // Each function between the ref and its use keeps it.
        { .source = "let f (r: ref<i64>) = fun () -> fun () -> snd (r, 1)\n",
          .name = "f",
          .arrows = "none; state; state" },
        { .source = inner, .name = "f", .arrows = "none; state" },
        { .source = each, .name = "f", .arrows = "console, state" },
        { .source = field, .name = "f", .arrows = "console" },
        { .source = topLevel, .name = "f", .arrows = "state" },
        // A function that lacks some arguments keeps the others.
        { .source = "let bump (r: ref<i64>) (n: i64) = r <- n\nlet f r = bump r\n",
          .name = "f",
          .arrows = "none; state" },
        { .source = "let second (r: ref<i64>) (a: str) (b: str) = b\nlet f r = second r\n",
          .name = "f",
          .arrows = "none; state; state" },
        { .source = "let second (r: ref<i64>) (b: str) = b\nlet f (r: ref<i64>) = r |> second\n",
          .name = "f",
          .arrows = "none; state" },
        { .source = "let second (r: ref<i64>) (b: str) = b\nlet f r = second r \"b\"\n",
          .name = "f",
          .arrows = "none" },
        // A function that uses one is kept in the same way.
        { .source = "let f (g: unit -> i64 uses state) = fun () -> snd (g, 1)\n",
          .name = "f",
          .arrows = "none; state; state" },
        { .source = "let f (g: unit -> i64) = fun () -> snd (g, 1)\n",
          .name = "f",
          .arrows = "none; + 0; + 0" },
        // Any other effect needs a call.
        { .source = "let say (s: str) = println s\nlet f () = fun () -> snd (say, 1)\n",
          .name = "f",
          .arrows = "none; none" },
        { .source = "let f () = (let n = ref 0 in [1] |> each (fun x -> ignore (n, x)))\n",
          .name = "f",
          .arrows = "state" },
    });
    auto const property =
        analysed(onAccount("let acct = { owner = \"a\"; balance = ref 1 }\n"
                           "let Owner with get () = acct.owner and set (v: str) = ignore (acct, v)\n"));
    CHECK(mismatchesOf(property).empty());
    CHECK(std::ranges::count_if(property.effects.bodies,
                                [](auto const& body) { return textOf(body.second.effects) == "state"; })
          == 2);
}

TEST_CASE("EffectWalkState: what a lazy or seq keeps", "[frontend][effects]")
{
    /// A source and its mismatches.
    struct Row
    {
        std::string_view source;
        std::string_view mismatches;
    };

    auto const rows = std::vector<Row> {
        { .source = "let f (r: ref<i64>) = lazy (snd (r, 1))\n",
          .mismatches = "1:34 Lazy given none allowed none what r\n" },
        { .source = "let f (r: ref<i64>) = seq { yield (snd (r, 1)) }\n",
          .mismatches = "1:41 Seq given none allowed diverge what r\n" },
        { .source = "type A = { n: ref<i64> }\nlet f (a: A) = lazy (snd (a, 1))\n",
          .mismatches = "2:27 Lazy given none allowed none what a\n" },
        { .source = "let f (g: unit -> i64 uses state) = lazy (snd (g, 1))\n",
          .mismatches = "1:48 Lazy given state allowed none\n" },
        { .source = "let f (g: unit -> i64) = lazy (snd (g, 1))\n",
          .mismatches = "1:37 Lazy given none allowed none what g\n" },
        // What is wrong with what it does is said once.
        { .source = "let f (g: unit -> i64 uses state) = lazy (g ())\n",
          .mismatches = "1:43 Lazy given state allowed none\n" },
        { .source = "let say (s: str) = println s\nlet f () = lazy (snd (say, 1))\n", .mismatches = "" },
    };
    for (auto const& row: rows)
    {
        INFO(row.source);
        CHECK(mismatchesOf(analysed(row.source)) == row.mismatches);
    }
}

TEST_CASE("EffectWalkState: refs and what runs later", "[frontend][effects]")
{
    checkArrows({ { .source = "let total (xs: list<i64>) = lazy {\n"
                              "    let acc = ref 0\n"
                              "    xs |> each (fun x -> acc <- acc.value + x)\n"
                              "    acc.value\n"
                              "}\n",
                    .name = "total",
                    .arrows = "none" } });
    CHECK(mismatchesOf(analysed("let ticks (): seq<i64> =\n"
                                "    let n = ref 0\n"
                                "    seq { yield n.value }\n"))
          == "3:17 Seq given none allowed diverge what n\n");
    CHECK(mismatchesOf(analysed("let knot (): i64 =\n"
                                "    let r = ref (lazy 0)\n"
                                "    r <- lazy (force r.value + 1)\n"
                                "    force r.value\n"))
          == "3:22 Lazy given none allowed none what r\n");
    // Also if it is state, and through a function.
    CHECK(mismatchesOf(analysed("let f () =\n"
                                "    let r = ref 0\n"
                                "    let get () = r.value\n"
                                "    (r, lazy (get ()))\n"))
          == "4:15 Lazy given none allowed none what r\n");
    CHECK(mismatchesOf(analysed("let total = ref 0\nlet l = lazy total.value\n"))
          == "2:14 Lazy given none allowed none what total\n");
}

TEST_CASE("EffectWalkState: refs and variables at the top level", "[frontend][effects]")
{
    checkMain({
        { .source = "let total = ref 0\ntotal <- 1\n", .effects = "none" },
        { .source = "let total = ref 0\n[1; 2] |> each (fun x -> total <- total.value + x)\n",
          .effects = "none" },
        { .source = "let mut n = 0\nn <- n + 1\n", .effects = "none" },
        { .source = "let total = ref 0\nlet add = each (fun x -> total <- total.value + x)\n",
          .effects = "state" },
        { .source = "let next = (let n = ref 0 in fun () -> n <- n.value + 1)\n", .effects = "state" },
        { .source = "module M =\n    let total = ref 0\nM.total <- 1\n", .effects = "none" },
    });
    CHECK(arrowsOf(analysed("let total = ref 0\nlet add = each (fun x -> total <- total.value + x)\n"), "add")
          == "state");
    CHECK(arrowsOf(analysed("let next = (let n = ref 0 in fun () -> n <- n.value + 1)\n"), "next")
          == "state");

    using enum FileKind;
    CHECK(both("let total = ref 0\ntotal <- 1\nlet f () = total <- 2\n", Script) == "state | state");
    CHECK(both("let mut n = 0\nn <- 1\nlet f () = n <- 2\n", Script) == "state | state");
    CHECK(both("let mut n = 0\nlet f () = n\n", Script) == "state | state");
    CHECK(both("let table = ref [1]\nlet f (): list<i64> = table.value\n", Module) == "state | none");
    CHECK(both("let mut private n = 0\nlet f (): i64 = n\n", Module) == "state | none");
    CHECK(both("let total = ref 0\nlet f () = 1\n", Session) == "none | state");
    CHECK(both("let mut n = 0\nn <- 1\nlet f () = 1\n", Session) == "none | state");

    auto const property = analysed("let total = ref 0\nlet p with get () = total.value\nignore p\n");
    CHECK(mainOf(property) == "state");
}

TEST_CASE("EffectWalkState: the cause is the use of the ref", "[frontend][effects]")
{
    auto const file = analysed("let counter () =\n    let n = ref 0\n    fun () -> n <- n.value + 1\n");
    auto const& causes = file.effects.bodies.at(nodeOf(file, "counter")).causes;
    REQUIRE(causes.size() == 1);
    CHECK(causes.front().kind == CauseKind::Ref);
    CHECK(causes.front().name == "n");
    CHECK(causes.front().range.line == 2);
}
