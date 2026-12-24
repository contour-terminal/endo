// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <format>
#include <map>
#include <memory>
#include <ranges>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/check/CommandPlaces.hpp>
#include <frontend/check/EffectInference.hpp>
#include <frontend/check/Endings.hpp>
#include <frontend/check/Library.hpp>
#include <frontend/check/ProcessorTime_testing.hpp>
#include <frontend/check/TestEffects.hpp>
#include <frontend/syntax/TestCorpus.hpp>

using namespace endo::frontend;
using namespace endo::frontend::testing;

TEST_CASE("EffectInference: effects arrive at the call, whatever way a function takes", "[frontend][effects]")
{
    checkMain({
        { "let f () = println 1\n", "none" },
        { "let f () = println 1\nf ()\n", "console" },
        { "let apply f x = f x\napply println 1\n", "console" },
        { "let apply f x = f x\nlet callIt g = g ()\napply callIt (fun () -> println 1)\n", "console" },
        { "let outer f =\n    let inner x = f x\n    inner 1\nouter println\n", "console" },
        { "let runAll steps =\n    for step in steps do step ()\nrunAll [(fun () -> println \"build\")]\n",
          "console" },
        { "let runAll steps =\n    for step in steps do step ()\nrunAll [(fun () -> ())]\n", "none" },
        { "let give k = k println\ngive (fun g -> g 1)\n", "console" },
        { "let shout = map (fun (s: str) -> println s)\n", "none" },
        { "let shout = map (fun (s: str) -> println s)\nignore (shout [\"a\"])\n", "console" },
        { "for g in [(fun (x: i64) -> println x); (fun _ -> ())] do g 1\n", "console" },
        { "let id x = x\n(id (fun () -> println 1)) ()\n", "console" },
        { "ignore ([[\"a\"]] |> map (map println))\n", "console" },
        { "[\"a\"] |> each (fun s -> println s)\n", "console" },
        { "ignore ((Some 1).map println)\n", "console" },
        { "let p = (Some 1).map\nignore (p println)\n", "console" },
        { "(trim >> println) \"a\"\n", "console" },
        { "(println << trim) \"a\"\n", "console" },
        { "(println _) \"a\"\n", "console" },
        { "\"a\" |> (trim >> println)\n", "console" },
        { "let later (u: str) = fun () -> fetch u\nignore (later \"a\")\n", "none" },
        { "let later (u: str) = fun () -> fetch u\nignore ((later \"a\") ())\n", "fs.write, net, random" },
        { "let compose f g = fun x -> g (f x)\n(compose trim println) \"a\"\n", "console" },
        { "let compose f g = fun x -> g (f x)\nlet c = compose trim println\n", "none" },
        { "time (fun () -> println 1)\n|> ignore\n", "console, clock" },
        { "ignore (exec \"ls\")\n", "none" },
        { "ignore (exec \"ls\" [])\n", "process" },
        { "let log (prefix: str) ...parts = println (join \" \" (prefix :: parts))\nlog \"a\"\n", "console" },
        { "let log (prefix: str) ...parts = println (join \" \" (prefix :: parts))\nlog \"a\" \"b\"\n",
          "console" },
        { "let log ...parts = println (join \" \" parts)\nlog ()\n", "console" },
        { "let all ...steps =\n    for step in steps do step ()\nall (fun () -> println 1) (fun () -> ())\n",
          "console" },
        { "let mk () = fun f -> f ()\n(mk ()) (fun () -> println 1)\n", "console" },
        { "let runAll = each (fun g -> g ())\nrunAll [(fun () -> println 1)]\n", "console" },
        { "let r = ref 0\n", "none" },
        { "let fresh () = [1; 2] |> map ref\nignore (fresh ())\n", "state" },
        { "ignore (force (lazy 1))\n", "none" },
        { "let f g = force g ()\nf (lazy (fun () -> println 1))\n", "console" },
        { "let f = if true then println else (fun (_: i64) -> ())\nf 1\n", "console" },
        { "let f (b: bool) =\n    let g = if b then println else ignore\n    g 1\nf true\n", "console" },
        { "let r: list<(i64 -> unit uses console)> = [] @ [println]\nr[0] 1\n", "console" },
    });
}

TEST_CASE("EffectInference: effects go through patterns", "[frontend][effects]")
{
    checkMain({
        { "match [(fun () -> println 1)] with\n| g :: _ -> g ()\n| [] -> ()\n", "console" },
        { "match [(fun () -> println 1)] with\n| [g] -> g ()\n| _ -> ()\n", "console" },
        { "match [(fun () -> println 1)] with\n| _ :: gs -> each (fun g -> g ()) gs\n| [] -> ()\n",
          "console" },
        { "match Some (fun () -> println 1) with\n| Some g -> g ()\n| None -> ()\n", "console" },
        { "let r: result<i64, (unit -> unit uses console)> = Error (fun () -> println 1)\n"
          "match r with\n| Error g -> g ()\n| Ok _ -> ()\n",
          "console" },
        { "type H = { run: unit -> unit uses console }\n"
          "match { run = fun () -> println 1 } with\n| { run } -> run ()\n",
          "console" },
        { "type U =\n    | Go of (unit -> unit uses console)\n    | No\n"
          "match Go (fun () -> println 1) with\n| Go g -> g ()\n| No -> ()\n",
          "console" },
        { "type Box<'a> = { value: 'a }\n"
          "let box = { value = fun () -> println 1 }\nbox.value ()\n",
          "console" },
        { "type Tree<'a> =\n    | Leaf\n    | Node of Tree<'a> * 'a\n"
          "match Node (Leaf, fun () -> println 1) with\n| Node (_, g) -> g ()\n| Leaf -> ()\n",
          "console" },
        { "match Some (fun () -> println 1) with\n| (Some g) as all ->\n    match all with\n"
          "    | Some h -> h ()\n    | None -> ()\n| None -> ()\n",
          "console" },
        { "match ((fun () -> println 1), (fun () -> ())) with\n| (g, _) -> g ()\n", "console" },
        { "match ((fun () -> println 1), (fun () -> ())) with\n| (_, g) -> g ()\n", "none" },
        { "let (f, n) = ((fun (x: i64) -> println x), 1)\nf n\n", "console" },
        { "(fun (g, x) -> g x) (println, 1)\n", "console" },
        { "ignore [for g in [(fun () -> println 1)] -> g ()]\n", "console" },
        { "((fun () -> println 1), 1).fst ()\n", "console" },
        { "let g = (Some (fun () -> println 1)) ?| (fun () -> ())\ng ()\n", "console" },
    });
}

TEST_CASE("EffectInference: effects survive rare ways", "[frontend][effects]")
{
    checkMain({
        // A local function that is generic, with two types.
        { "let f () =\n    let same x = x\n    ignore (same 1)\n    (same (fun () -> println 1)) ()\nf ()\n",
          "console" },
        { "let f () =\n    let run g x = g x\n    run ignore \"a\"\n    run println 1\nf ()\n", "console" },
        { "type U =\n    | A of (unit -> unit uses console)\n    | B of (unit -> unit uses net)\n"
          "let f (u: U) =\n    match u with\n    | A g | B g -> g ()\nf (B (fun () -> ()))\n",
          "console, net" },
        { "let f (r: result<i64, (unit -> unit uses console)>) = Ok (r?)\n"
          "match f (Ok 1) with\n| Error g -> g ()\n| Ok _ -> ()\n",
          "console" },
        { "type H = { run: i64 -> unit uses console; id: i64 }\n"
          "let h = { run = ignore; id = 1 }\nlet i = { h with run = println }\ni.run 1\n",
          "console" },
        { "let rec f = fun (n: i64) -> if n == 0 then println n else f (n - 1)\nf 3\n", "console" },
        { "let add a b =\n    println a\n    a + b\nlet p = add 1\n", "none" },
        { "let add a b =\n    println a\n    a + b\nlet p = add 1\nignore (p 2)\n", "console" },
        { "let say = println\nsay 1\n", "console" },
        { "let f () =\n    let m = map\n    m println [1]\nignore (f ())\n", "console" },
        { "module M =\n    let f () = println 1\nM.f ()\n", "console" },
        { "let f () =\n    let rec go n = if n == 0 then stop () else go (n - 1)\n    and stop () = println "
          "1\n"
          "    go 3\nf ()\n",
          "console" },
        // A local group in a function of a group at the top level.
        { "let rec f (n: i64): unit =\n    let rec go (m: i64): unit = if m == 0 then g n else go (m - 1)\n  "
          "  go n\n"
          "and g (n: i64): unit = if n == 0 then println n else f (n - 1)\nf 1\n",
          "console" },
        { "let mk () =\n    let g = fun f -> f ()\n    g (fun () -> println 1)\n    g\n(mk ()) (fun () -> "
          "())\n",
          "console" },
        { "let r = try\n            Some (fun () -> println 1)\n        with\n        | _ -> fun () -> ()\nr "
          "()\n",
          "console" },
        { "let f (o: option<(unit -> unit)>) =\n    match o with\n    | Some g -> g ()\n    | None -> ()\n"
          "f None\n",
          "none" },
    });
    // The limit of a function that is one of two results reaches the caller.
    auto const either =
        analysed("let mk c = if c then (fun (f: unit -> unit uses net) -> f ()) else (fun f -> f ())\n"
                 "(mk true) (fun () -> println 1)\n");
    CHECK(mismatchesOf(either) == "2:11 Argument given console allowed net taker mk\n");
}

TEST_CASE("EffectInference: the types of definitions have effects", "[frontend][effects]")
{
    /// A source and the effects at the arrows of its definition `f`.
    struct Row
    {
        std::string_view source;
        std::string_view arrows;
    };

    auto const rows = std::vector<Row> {
        { "let f () = println 1\n", "console" },
        { "let f g x = g x\n", "none; + 0; + 0" },
        { "let f g =\n    let inner x = g x\n    inner 1\n", "+ 0; + 0" },
        { "let f k = k println\n", "+ 0; + 0; console" },
        { "let f = map (fun (s: str) -> println s)\n", "console" },
        { "let f a b = fun x -> b (a x)\n", "none; + 0; none; + 1; + 0 1" },
        { "type H = { run: i64 -> unit uses console }\nlet f (h: H) = h.run 1\n", "console" },
        { "type Handler = (str -> unit uses net) where true\nlet f (h: Handler) = h \"a\"\n", "net" },
        { "let f (g: unit -> unit uses net) = g ()\n", "net; net" },
        { "let rec f g xs =\n    match xs with\n    | [] -> ()\n    | x :: rest ->\n        g x\n        f g "
          "rest\n",
          "none; + 0; + 0" },
        { "let rec f g xs =\n    match xs with\n    | [] -> ()\n    | x :: rest ->\n        g x\n"
          "        f (fun y -> println y) rest\n",
          "none; + 0; console + 0" },
        { "let f () = fun g -> g ()\n", "none; + 1; + 1" },
        { "let f = each (fun g -> g ())\n", "+ 0; + 0" },
        { "let f () = [fun g -> g ()]\n", "none; none; none" },
        { "let f () = fun (g: unit -> unit uses net) -> g ()\n", "none; net; net" },
        { "let f g = g\n", "none" },
        { "let f (g: unit -> unit) = g\n", "none; + 0; + 0" },
        { "let f (g: (str -> unit uses console) -> unit) = g println\n", "+ 0; + 0; console" },
        { "let f () =\n    let mut act = fun () -> ()\n    act <- (fun () -> println 1)\n    act ()\n",
          "console" },
        // `break` in front of the head is no matter: the numbers of two functions in a group stay apart.
        { "let rec f g n = if n == 0 then () else h g (n - 1)\nand h k n =\n    k ()\n    f (fun () -> "
          "println 1) n\n",
          "none; + 0; console + 0" },
        { "let f (s: seq<i64>) =\n    for x in s do ()\n", "diverge" },
        { "let f (s: seq<i64>) = Seq.take 3 s\n", "diverge" },
        { "let f () =\n    while true do ()\n", "diverge" },
        { "let f g\n    uses net\n  =\n    g ()\n", "net + 0; + 0" },
    };
    for (auto const& [source, arrows]: rows)
    {
        INFO(source);
        auto const file = analysed(source);
        CHECK(arrowsOf(file, "f") == arrows);
        CHECK(mismatchesOf(file).empty());
    }
    CHECK(typeOf(analysed("let shout = map (fun (s: str) -> println s)\n"), "shout")
          == "list<str> -> list<unit> uses console");
    auto const handler = analysed("type Handler = (str -> unit uses net) where true\n"
                                  "let go (h: Handler) (f: str -> unit) = f \"a\"\n");
    CHECK(typeOf(handler, "go") == "Handler -> (str -> unit) -> unit");
}

TEST_CASE("EffectInference: a function is given where its effects are not allowed", "[frontend][effects]")
{
    /// A source and its mismatches.
    struct Row
    {
        std::string_view source;
        std::string_view mismatches;
    };

    auto const rows = std::vector<Row> {
        { "let run (f: unit -> unit uses net) = f ()\nrun (fun () -> println 1)\n",
          "2:5 Argument given console allowed net taker run\n" },
        { "let run (f: unit -> unit uses net) = f ()\nlet go g = run g\n",
          "2:16 Argument given none allowed net taker run what g\n" },
        { "let run (f: unit -> unit uses process) = f ()\nrun (fun () -> println 1)\n", "" },
        { "let f: unit -> unit = fun () -> println 1\n",
          "1:23 Written given console allowed none taker f\n" },
        { "type H = { run: i64 -> unit }\nlet h = { run = println }\n",
          "2:17 Field given console allowed none taker run\n" },
        { "type U =\n    | Go of (unit -> unit)\nlet u = Go (fun () -> println 1)\n",
          "3:12 Field given console allowed none taker Go\n" },
        { "let mk2 () = fun f -> lazy (f ())\n", "1:29 Lazy given none allowed none what f\n" },
        { "let hs () = [fun f -> f ()]\nmatch hs () with\n| h :: _ -> h (fun () -> println 1)\n| [] -> ()\n",
          "3:15 Argument given console allowed none taker hs\n" },
        { "let x = lazy (println 1)\n", "1:15 Lazy given console allowed none\n" },
        { "let x = seq { yield (env \"A\") }\n", "1:22 Seq given env allowed diverge\n" },
        { "let later f = lazy (f ())\n", "1:21 Lazy given none allowed none what f\n" },
        { "let later (f: unit -> 'a uses none) = lazy (f ())\n", "" },
        { "let mapSeq f (s: seq<'a>) = seq { for x in s do yield (f x) }\n",
          "1:56 Seq given none allowed diverge what f\n" },
        { "let mapSeq (f: 'a -> 'b uses none) (s: seq<'a>) = seq { for x in s do yield (f x) }\n", "" },
        { "let x = seq { while true do yield 1 }\n", "" },
        { "let f () =\n    let helper g = g ()\n    helper (fun () -> println 1)\n    lazy (helper (fun () "
          "-> ()))\n",
          "4:11 Lazy given console allowed none helper helper\n" },
        { "type Handler = (str -> unit) where true\nlet h = Handler println\n",
          "2:17 Argument given console allowed none taker Handler\n" },
    };
    for (auto const& [source, mismatches]: rows)
    {
        INFO(source);
        CHECK(mismatchesOf(analysed(source)) == mismatches);
    }
    auto const written = analysed("let run (f: unit -> unit uses net) = f ()\nrun (fun () -> println 1)\n");
    REQUIRE(written.effects.mismatches.size() == 1);
    REQUIRE(written.effects.mismatches.front().written.has_value());
    CHECK(written.effects.mismatches.front().written->column == 13);
}

TEST_CASE("EffectInference: functions in records and unions with type parameters", "[frontend][effects]")
{
    auto const box = [](std::string_view rest) {
        return std::format("type Box<'a> = {{ value: 'a }}\n"
                           "type Tree<'a> =\n    | Leaf\n    | Node of Tree<'a> * 'a\n"
                           "type Sink<'a> = {{ put: 'a -> unit uses console }}\n"
                           "type Cell<'a> = {{ get: unit -> 'a; put: 'a -> unit }}\n"
                           "let loud (s: str) = println s\n"
                           "let quiet (s: str) = ()\n{}",
                           rest);
    };

    /// What follows those types, what the top-level code does, and the mismatches.
    struct Row
    {
        std::string_view source;
        std::string_view effects;
        std::string_view mismatches = {};
    };

    auto const rows = std::vector<Row> {
        // What a definition returns has the effects of its parameters.
        { "let mk (f: str -> unit) = { value = f }\n(mk loud).value \"a\"\n", "console" },
        { "let mk (f: str -> unit) = { value = f }\n(mk quiet).value \"a\"\n", "none" },
        { "let mk (f: str -> unit) = Some { value = f }\n"
          "match mk loud with\n| Some b -> b.value \"a\"\n| None -> ()\n",
          "console" },
        { "let mk (f: str -> unit) = Node (Leaf, fun () -> f \"x\")\n"
          "match mk loud with\n| Node (_, g) -> g ()\n| Leaf -> ()\n",
          "console" },
        { "let mk (f: str -> unit) (g: str -> unit) (c: bool) = if c then { value = f } else { value = g }\n"
          "(mk quiet loud true).value \"a\"\n",
          "console" },
        { "let action step = { value = fun () -> step \"a\" }\n"
          "let runAll actions = for a in actions do a.value ()\n"
          "runAll [action loud]\n",
          "console" },
        // A type whose parameter is given and taken.
        { "let mk (f: str -> unit) = { get = (fun () -> f); put = ignore }\n((mk loud).get ()) \"a\"\n",
          "console" },
        { "let mk (f: str -> unit) = { get = (fun () -> f); put = ignore }\nlet c = mk quiet\nc.put loud\n",
          "none",
          "11:7 Argument given console allowed none taker c\n" },
        // No value of such a type can be changed, so one that does less fits.
        { "let all = [{ value = loud }; { value = quiet }]\nfor b in all do b.value \"a\"\n", "console" },
        { "let a = { value = loud }\nlet b = { value = quiet }\nlet all = [a; b]\n"
          "for b in all do b.value \"a\"\n",
          "console" },
        { "let show (b: Box<(str -> unit uses console)>) = b.value \"a\"\nlet b = { value = quiet }\nshow "
          "b\n",
          "console" },
        { "let show (b: Box<(str -> unit uses none)>) = b.value \"a\"\nlet b = { value = loud }\nshow b\n",
          "none",
          "11:6 Argument given console allowed none taker show\n" },
        // Here the direction is the other one.
        { "let run (s: Sink<(str -> unit uses none)>) = ()\n"
          "let s: Sink<(str -> unit uses console)> = { put = fun f -> f \"a\" }\nrun s\n",
          "none" },
        { "let run (s: Sink<(str -> unit uses console)>) = s.put loud\n"
          "let s: Sink<(str -> unit uses none)> = { put = fun f -> f \"a\" }\nrun s\n",
          "console",
          "11:5 Argument given console allowed none taker s\n" },
    };
    for (auto const& [rest, effects, mismatches]: rows)
    {
        auto const source = box(rest);
        INFO(source);
        auto const file = analysed(source);
        CHECK(mainOf(file) == effects);
        CHECK(mismatchesOf(file) == mismatches);
        CHECK(file.effects.notKnown.empty());
    }

    // What the file really does goes the same way.
    auto const real = analysed("type Box<'a> = { value: 'a }\n"
                               "let say (s: str): unit = println s\n"
                               "let private b = { value = say }\n"
                               "let private f () = b.value \"a\"\n",
                               {},
                               endo::typedtree::FileKind::Module);
    CHECK(toString(real.effects.bodies.at(nodeOf(real, "f")).complete) == "console");
}

TEST_CASE("EffectInference: a type that stands for another one, with parameters", "[frontend][effects]")
{
    constexpr auto Types = std::string_view { "type W<'a> = (list<'a>) where true\n"
                                              "type O<'a> = (option<'a>) where true\n"
                                              "type Two<'a, 'b> = (W<('a, 'b)>) where true\n"
                                              "type Twice<'a> = (('a, 'a)) where true\n"
                                              "let say (s: str) = (let _ = println s in s)\n" };
    auto const fileWith = [&](std::string_view rest) {
        auto file = analysed(std::format("{}{}", Types, rest));
        CHECK(file.effects.notKnown.empty());
        return file;
    };
    auto const good = [&](std::string_view rest, std::string_view arrows) {
        INFO(rest);
        auto const file = fileWith(rest);
        CHECK(arrowsOf(file, "f") == arrows);
        CHECK(mismatchesOf(file).empty());
    };
    good("let f: W<(str -> str uses console)> = W [say]\n", "console");
    good("let f: W<list<(str -> str uses console)>> = W [[say]]\n", "console");
    good("let f: Two<i64, (str -> str uses console)> = Two (W [(1, say)])\n", "console");
    good("let f: Twice<(str -> str uses console)> = Twice (trim, say)\n", "console");
    good("let f = Twice (trim, say)\n", "console");
    good("let f (h: O<(str -> str)>) = 1\n", "none; none");
    good("let f (h: O<(str -> str uses console)>) = 1\n", "none; console");
    good("let f (h: O<(str -> str uses none)>) = 1\nignore (f (O (Some trim)))\n", "none; none");
    good("let f (h: W<(str -> str uses console)>) =\n    for g in h do ignore (g \"a\")\n",
         "console; console");

    CHECK(mismatchesOf(fileWith("let hs: O<list<(str -> str)>> = O (Some [say])\n"))
          == "6:33 Written given console allowed none taker hs\n");
    CHECK(mismatchesOf(fileWith("let f (h: O<(str -> str)>) = 1\nignore (f (O (Some say)))\n"))
          == "7:11 Argument given console allowed none taker f\n");
    CHECK(
        mainOf(fileWith("let hs: W<(str -> str uses console)> = W [say]\nfor h in hs do ignore (h \"a\")\n"))
        == "console");

    // The same from another module.
    auto exports = exportsOf({ { .name = "Tools",
                                 .source = "type W<'a> = (list<'a>) where true\n"
                                           "let hs: W<(str -> str uses console)> = W []\n" } });
    auto const tools = analysed("type W<'a> = (list<'a>) where true\n"
                                "let hs: W<(str -> str uses console)> = W []\n",
                                {},
                                endo::typedtree::FileKind::Module);
    auto interface = *exports.at("Tools");
    interface.values.at("hs").effects = ValueEffects {
        .type = tools.effects.definitions.at(nodeOf(tools, "hs")), .get = LatentEffects {}, .set = {}
    };
    exports.at("Tools") = std::make_shared<ModuleInterface>(std::move(interface));
    CHECK(mainOf(analysed("import Tools\nfor h in Tools.hs do ignore (h \"a\")\n", exports)) == "console");
}

TEST_CASE("EffectInference: every part of an expression counts", "[frontend][effects]")
{
    checkMain({
        { "(println >> ignore) \"a\"\n", "console" },
        { "(ignore << println) \"a\"\n", "console" },
        { "let go (f: str -> str -> unit) = f \"a\" \"b\"\ngo (fun a b -> println b)\n", "console" },
        { "let go (f: str -> str -> unit) = f \"a\" \"b\"\n"
          "let first (a: str) =\n    println a\n    fun (b: str) -> ()\ngo first\n",
          "console" },
        { "match 1 with\n| n when env \"A\" == None -> ()\n| _ -> ()\n", "env" },
        { "ignore [for n in [1] when env \"A\" == None -> n]\n", "env" },
        { "try () finally println 1\n", "console" },
        { "while env \"A\" == None do ()\n", "env, diverge" },
        { "ignore (true && env \"A\" == None)\n", "env" },
        { "ignore (true || env \"A\" == None)\n", "env" },
        { "ignore (None == env \"A\")\n", "env" },
        { "ignore (1 + rand 1 2)\n", "random" },
        { "ignore ([1; 2][rand 0 1])\n", "random" },
        { "ignore (& echo (toText (rand 0 1)))\n", "random" },
        { "ignore ((Some (fun () -> println 1)).map (fun g -> g ()))\n", "console" },
        { "let f (r: result<i64, (unit -> unit uses console)>) =\n"
          "    try\n        ignore (r?)\n        Ok 1\n    with\n    | Error g ->\n        g ()\n        1\n"
          "ignore (f (Ok 1))\n",
          "console" },
    });
    // What a function in a returned list may be given stays there.
    CHECK(mismatchesOf(analysed("let hs () = [fun (g: unit -> unit uses net) -> g ()]\n"
                                "for h in hs () do h (fun () -> println 1)\n"))
          == "2:21 Argument given console allowed net taker hs\n");
}

TEST_CASE("EffectInference: the catalogue says something about every function", "[frontend][effects]")
{
    auto const& catalogue = Catalogue::builtIn();
    for (auto const& function: catalogue.functions())
    {
        INFO(function.name);
        CHECK(function.effects.arrows.size() == countArrows(function.type.types, function.type.type));
    }
    // The inference takes it for granted that no type of the catalogue holds a function.
    for (auto const& type: catalogue.types())
    {
        INFO(type.name);
        auto hasFunction = false;
        auto const visit = [&](this auto const& self, auto const& node) -> void {
            if constexpr (std::is_same_v<std::remove_cvref_t<decltype(node)>, syntax::TypeExpr>)
                hasFunction = hasFunction || std::holds_alternative<syntax::FunctionType>(node.node);
            syntax::forEachChild(node, self);
        };
        if (type.declaration != nullptr)
            std::visit([&](auto const& definition) { syntax::forEachChild(definition, visit); },
                       type.declaration->definition);
        CHECK_FALSE(hasFunction);
    }
}

TEST_CASE("EffectInference: the order of a group does not matter", "[frontend][effects]")
{
    checkMain({
        { "let rec f (x: i64): unit = g x\nand g = fun (y: i64) -> println y\nf 1\n", "console" },
        { "let rec a = fun (x: i64) -> (if x == 0 then () else b x)\n"
          "and b = fun (y: i64) -> println y\na 1\n",
          "console" },
        { "let f () =\n    let rec a = fun (x: i64) -> (if x == 0 then () else b x)\n"
          "    and b = fun (y: i64) -> println y\n    a 1\nf ()\n",
          "console" },
        { "let f () =\n    let rec a (x: i64): unit = b x\n    and b = fun (y: i64) -> println y\n    a 1\nf "
          "()\n",
          "console" },
        { "let rec f (x: i64): unit = g ignore x\nand g = fun k (y: i64) -> k y\nf 1\n", "none" },
        { "let rec f (x: i64): unit = g println x\nand g = fun k (y: i64) -> k y\nf 1\n", "console" },
    });
    CHECK(arrowsOf(analysed("let rec f (x: i64): unit = g x\nand g = fun (y: i64) -> println y\n"), "f")
          == "console");
}

TEST_CASE("EffectInference: a local declaration hides no parameter of the function around it",
          "[frontend][effects]")
{
    constexpr auto Source = std::string_view { "let outer f =\n"
                                               "    let inner g\n"
                                               "        uses none\n"
                                               "      =\n"
                                               "        g ()\n"
                                               "        f ()\n"
                                               "    inner (fun () -> ())\n"
                                               "outer (fun () -> println 1)\n" };
    auto const file = analysed(Source);
    CHECK(arrowsOf(file, "outer") == "+ 0; + 0");
    CHECK(mainOf(file) == "console");
    // The numbers are those of `outer`, so they do not stand at the inner one.
    auto const inner = std::ranges::find_if(
        file.effects.bodies, [&](auto const& each) { return each.first != nodeOf(file, "outer"); });
    REQUIRE(inner != file.effects.bodies.end());
    CHECK(textOf(inner->second.effects) == "none");
}

TEST_CASE("EffectInference: an endless sequence is no effect until it runs", "[frontend][effects]")
{
    checkMain({ { "let x = seq { while true do yield 1 }\n", "none" } });
}

TEST_CASE("EffectInference: callers count what a function declares", "[frontend][effects]")
{
    checkMain({
        { "let run f\n    uses console\n  =\n    println \"x\"\n    f ()\n"
          "run (fun () -> ignore (fetch \"a\"))\n",
          "console, fs.write, net, random" },
        { "let mk (u: str)\n    uses none\n  = fun () -> fetch u\nignore ((mk \"a\") ())\n",
          "fs.write, net, random" },
        { "let mk (u: str)\n    uses none\n  = fun () -> fetch u\nignore (mk \"a\")\n", "none" },
    });
    auto const idle = analysed("let f ()\n    uses net\n  = ()\nf ()\n");
    CHECK(mainOf(idle) == "net");
    CHECK(toString(idle.effects.main.complete) == "none");

    // An exported function without `uses`: the mistake is there, and not at each caller.
    auto const exported = analysed(
        "let f (): unit = println 1\nlet private g () = f ()\n", {}, endo::typedtree::FileKind::Module);
    auto const& body = exported.effects.bodies.at(nodeOf(exported, "f"));
    CHECK(textOf(body.effects) == "console");
    auto const& caller = exported.effects.bodies.at(nodeOf(exported, "g"));
    CHECK(textOf(caller.effects) == "none");
    CHECK(toString(caller.complete) == "console");
    CHECK(arrowsOf(exported, "f") == "none");
}

TEST_CASE("EffectInference: the value of a module is no call", "[frontend][effects]")
{
    auto const file =
        analysed("let p: str -> unit uses console = (println _)\n", {}, endo::typedtree::FileKind::Module);
    CHECK(mainOf(file) == "none");
    CHECK(arrowsOf(file, "p") == "console");
    CHECK(mismatchesOf(file).empty());
}

TEST_CASE("EffectInference: modules bring the effects of their interface", "[frontend][effects]")
{
    auto exports = exportsOf({ { .name = "Tools",
                                 .source = "type H = { run: str -> unit uses net }\n"
                                           "type Handler = (str -> unit uses net) where true\n"
                                           "let shout (s: str): unit = println s\n"
                                           "let apply (f: str -> unit): unit = f \"a\"\n"
                                           "let handlers: list<(str -> unit)> = []\n" } });
    auto interface = *exports.at("Tools");
    auto const effects = [](std::vector<LatentEffects> arrows) {
        return ValueEffects { .type = { .arrows = std::move(arrows) }, .get = LatentEffects {}, .set = {} };
    };
    using endo::typedtree::Effect;
    interface.values.at("shout").effects = effects({ { .own = { Effect::Console }, .ofParameters = {} } });
    interface.values.at("apply").effects =
        effects({ { .own = {}, .ofParameters = { 0 } }, { .own = {}, .ofParameters = { 0 } } });
    interface.values.at("handlers").effects = effects({ { .own = { Effect::Console }, .ofParameters = {} } });
    std::get<std::vector<TypePart>>(interface.types.at("H").parts->definition).front().effects = {
        .arrows = { { .own = { Effect::Net }, .ofParameters = {} } }
    };
    std::get<ConversionParts>(interface.types.at("Handler").parts->definition).effects = {
        .arrows = { { .own = { Effect::Net }, .ofParameters = {} } }
    };
    exports.at("Tools") = std::make_shared<ModuleInterface>(std::move(interface));
    auto const mainWith = [&](std::string_view code) {
        return mainOf(analysed(std::format("import Tools\n{}", code), exports));
    };
    CHECK(mainWith("Tools.shout \"a\"\n") == "console");
    CHECK(mainWith("Tools.apply println\n") == "console");
    CHECK(mainWith("Tools.apply ignore\n") == "none");
    CHECK(mainWith("for h in Tools.handlers do h \"a\"\n") == "console");
    CHECK(mainWith("let go (h: Tools.H) = h.run \"a\"\ngo { run = ignore }\n") == "net");
    CHECK(mainWith("let go (h: Tools.Handler) = h \"a\"\ngo (Tools.Handler ignore)\n") == "net");
}

TEST_CASE("EffectInference: a cause leads to the place", "[frontend][effects]")
{
    auto const file = analysed("let f () =\n"
                               "    [1] |> each (fun x -> println x)\n"
                               "    println 2\n"
                               "f ()\n");
    auto const& body = file.effects.bodies.at(nodeOf(file, "f"));
    REQUIRE(body.causes.size() == 1);
    CHECK(body.causes.front().name == "println");
    CHECK(body.causes.front().range.line == 2);
    CHECK_FALSE(body.causes.front().through.has_value());
    REQUIRE(file.effects.main.causes.size() == 1);
    CHECK(file.effects.main.causes.front().name == "f");
    CHECK(file.effects.main.causes.front().range.line == 4);
    CHECK(file.effects.main.causes.front().through == nodeOf(file, "f"));
}

TEST_CASE("EffectInference: what a measure could show is not completed", "[frontend][effects]")
{
    auto const source = inferred("let rec f (n: i64): i64 = if n == 0 then 0 else f (n / 2)\n");
    REQUIRE(source.diagnostics.empty());
    auto const node = source.file.resolved.bindings.front().node;
    auto const effectsWith = [&](std::string measure) {
        auto endings = Endings {};
        endings.functions.emplace(
            node, EndingOf { .ending = Ending::NotShown, .range = {}, .measure = std::move(measure) });
        return inferEffects(source.file, {}, endings, Catalogue::builtIn(), {}).bodies.at(node);
    };
    CHECK(toString(effectsWith({}).complete) == "diverge");
    CHECK(toString(effectsWith("n").complete) == "none");
    CHECK(textOf(effectsWith("n").effects) == "diverge");
}

TEST_CASE("EffectInference: a recursion of which nothing is known may never end", "[frontend][effects]")
{
    for (auto const* const program: { "let rec f (n: i64): i64 = if n == 0 then 0 else f (n - 1)\n",
                                      "let rec f = fun (n: i64) -> if n == 0 then 0 else f (n - 1)\n" })
    {
        INFO(program);
        auto const source = inferred(program);
        REQUIRE(source.diagnostics.empty());
        auto const node = source.file.resolved.bindings.front().node;
        auto const effectsWith = [&](Endings const& endings) {
            return toString(
                inferEffects(source.file, {}, endings, Catalogue::builtIn(), {}).bodies.at(node).complete);
        };
        CHECK(effectsWith({}) == "diverge");
        CHECK(effectsWith({ .functions = { { node, { .ending = Ending::Shown } } } }) == "none");
        CHECK(effectsWith({ .straight = { node } }) == "none");
    }
    // Each function of a `let rec` has an entry.
    auto const group =
        inferred("let rec f (n: i64): i64 = n\nand g (n: i64): i64 = if n > 0 then g (n - 1) else 0\n"
                 "let h (n: i64): i64 = n\n");
    auto reports = Reports {};
    auto const endings = findEndings(group.file, Catalogue::builtIn(), {}, reports);
    auto const& bindings = group.file.resolved.bindings;
    CHECK(endings.straight == std::unordered_set { bindings[0].node });
    CHECK(endings.functions.size() == 1);
    CHECK(endings.functions.contains(bindings[1].node));
}

TEST_CASE("EffectInference: where 'process' is allowed, 'state' is not", "[frontend][effects]")
{
    auto const mismatchWith = [](std::string_view function) {
        return mismatchesOf(analysed(std::format("let mut n = 0\n"
                                                 "let run (f: unit -> unit uses process) = f ()\n"
                                                 "run (fun () -> {})\n",
                                                 function)));
    };
    // It implies all others.
    CHECK(mismatchWith("ignore (File.exists \"a\")").empty());
    CHECK(mismatchWith("ignore (fetch \"a\")").empty());
    CHECK(mismatchWith("n <- 1") == "3:5 Argument given state allowed process taker run\n");
}

TEST_CASE("EffectInference: what is shared is state", "[frontend][effects]")
{
    CHECK(arrowsOf(analysed("let mut n = 0\nlet f () = n <- 1\n"), "f") == "state");
    CHECK(arrowsOf(analysed("let mut n = 0\nlet f () = n\n"), "f") == "state");
    CHECK(arrowsOf(analysed("let f (r: ref<i64>) = r.value\n"), "f") == "state");
}

TEST_CASE("EffectInference: a very large type is an error", "[frontend][effects]")
{
    // Each has twice as many functions as the one in front of it.
    auto source = std::string { "let f0 (x: i64) = println x\nlet p0 = (f0, f0)\n" };
    constexpr auto Steps = 11;
    for (auto const index: std::views::iota(1, Steps))
        source += std::format("let p{} = (p{}, p{})\n", index, index - 1, index - 1);
    auto const file = analysed(source);
    // Only the first place, and whatever is done with it can do anything.
    REQUIRE(file.effects.mismatches.size() == 1);
    CHECK(file.effects.mismatches.front().range.line == Steps);
    CHECK(file.effects.mismatches.front().kind == EffectMismatch::Kind::TooLarge);
    auto projection = std::string {};
    for ([[maybe_unused]] auto const index: std::views::iota(0, Steps))
        projection += ".fst";
    CHECK(mainOf(analysed(source + std::format("p{}{} 1\n", Steps - 1, projection))) == "process, state");

    // In a field, whose limits would be lost.
    auto functions = std::string { "loud" };
    auto type = std::string { "(str -> str)" };
    for ([[maybe_unused]] auto const index: std::views::iota(0, 10))
    {
        functions = std::format("({}, {})", functions, functions);
        type = std::format("({}, {})", type, type);
    }
    auto const field = analysed(std::format("type R = {{ fs: {} }}\n"
                                            "let loud (s: str) = s\n",
                                            type)
                                + "let run (r: R) = r.fs\n");
    REQUIRE(field.effects.mismatches.size() == 1);
    CHECK(field.effects.mismatches.front().kind == EffectMismatch::Kind::TooLarge);
}

TEST_CASE("EffectInference: what is not known can do anything", "[frontend][effects]")
{
    auto exports = exportsOf({ { .name = "Tools",
                                 .source = "type H = { run: str -> unit uses net }\n"
                                           "type Handler = (str -> unit uses net) where true\n"
                                           "type Plain = { size: i64 }\n"
                                           "let shout (s: str): unit = println s\n"
                                           "let apply (f: str -> unit): unit = f \"a\"\n"
                                           "let handlers: list<(str -> unit)> = []\n"
                                           "let number = 1\n" } });
    // An interface whose types say nothing about effects.
    auto interface = *exports.at("Tools");
    std::get<std::vector<TypePart>>(interface.types.at("H").parts->definition).front().effects = {};
    std::get<ConversionParts>(interface.types.at("Handler").parts->definition).effects = {};
    exports.at("Tools") = std::make_shared<ModuleInterface>(std::move(interface));
    auto const fileWith = [&](std::string_view code) {
        return analysed(std::format("import Tools\n{}", code), exports);
    };
    for (auto const* const code: { "Tools.shout \"a\"\n",
                                   "Tools.apply ignore\n",
                                   "for h in Tools.handlers do h \"a\"\n",
                                   "let go (h: Tools.H) = h.run \"a\"\ngo { run = ignore }\n",
                                   "let go (h: Tools.Handler) = h \"a\"\ngo (Tools.Handler ignore)\n",
                                   "let go f = Tools.apply f\ngo ignore\n",
                                   // It could be a `let mut`.
                                   "ignore Tools.number\n" })
    {
        INFO(code);
        auto const file = fileWith(code);
        CHECK(mainOf(file) == "process, state");
        CHECK(mismatchesOf(file).empty());
        CHECK_FALSE(file.effects.notKnown.empty());
    }
    // Without a function in the type, nothing can be missing.
    for (auto const* const code: { "let f (p: Tools.Plain) = p.size\n" })
    {
        INFO(code);
        auto const file = fileWith(code);
        CHECK(mainOf(file) == "none");
        CHECK(file.effects.notKnown.empty());
    }
    // A `while` of which nothing is said may not end.
    auto const loop = inferred("while true do ()\n");
    CHECK(toString(inferEffects(loop.file, {}, {}, Catalogue::builtIn(), {}).main.effects.own) == "diverge");
}

TEST_CASE("EffectInference: the time grows with the size", "[frontend][effects]")
{
    /// Makes a program of a size.
    using MakeSource = std::string (*)(int);
    auto const programs = std::vector<std::pair<int, MakeSource>> {
        { 1000,
          [](int count) {
              auto source = std::string { "let f0 () = println 1\n" };
              for (auto const index: std::views::iota(1, count))
                  source += std::format("let f{} () = f{} ()\n", index, index - 1);
              return source;
          } },
        { 100,
          [](int count) {
              auto source = std::string { "let rec f0 (n: i64): unit = f1 n\n" };
              for (auto const index: std::views::iota(1, count))
                  source += std::format("and f{} (n: i64): unit = f{} n\n", index, (index + 1) % count);
              return source;
          } },
        { 5000,
          [](int count) {
              auto source = std::string { "let all = [" };
              for (auto const index: std::views::iota(0, count))
                  source += std::format("{}(fun (x: i64) -> println x)", index == 0 ? "" : "; ");
              return source + "]\nfor f in all do f 1\n";
          } },
        { 1000,
          [](int count) {
              auto source = std::string {};
              for (auto const index: std::views::iota(0, count))
                  source += std::format("let r{0} = ref 0\nr{0} <- 1\nlet f{0} = each (fun x -> r{0} <- x)\n",
                                        index);
              return source;
          } },
        { 1000,
          [](int count) {
              auto source = std::string { "let f () =\n" };
              for (auto const index: std::views::iota(0, count))
                  source +=
                      std::format("    let r{0} = ref 0\n    [1] |> each (fun x -> r{0} <- x)\n", index);
              return source;
          } },
    };
    constexpr auto MaxGrowth = 6.0;
    // Below this, the clock is too coarse to compare.
    constexpr auto Shortest = 0.002;
    for (auto const& [half, make]: programs)
    {
        auto const timeFor = [&](int count) {
            auto const file = inferred(make(count));
            REQUIRE(file.diagnostics.empty());
            return timeOf([&] { std::ignore = inferEffects(file.file, {}, {}, Catalogue::builtIn(), {}); });
        };
        auto const shorter = std::max(timeFor(half), Shortest);
        CHECK(timeFor(2 * half) < MaxGrowth * shorter);
    }
}

TEST_CASE("EffectInference: what the code of the library does is what it declares", "[frontend][effects]")
{
    for (auto const& [name, file]: builtInLibrary().files)
    {
        INFO(name);
        // Which of its loops end is another question.
        auto endings = loopsIn(file.resolved.file);
        for (auto& loop: endings.loops | std::views::values)
            loop.ending = Ending::Shown;
        auto const effects = inferEffects(file, {}, endings, builtInLibrary().catalogue, {});
        CHECK(effects.notKnown.empty());
        CHECK(mismatchesOf({ .source = {}, .effects = effects }).empty());
        for (auto const& binding: file.resolved.bindings)
        {
            auto const body = effects.bodies.find(binding.node);
            auto const* const known =
                builtInLibrary().catalogue.findFunction(libraryNameOf(name, binding.name));
            if (body == effects.bodies.end() || known == nullptr || known->arity == 0)
                continue;
            INFO(binding.name);
            auto const declared = effectsAtArgument(known->type, known->effects, known->arity);
            auto const& real = body->second.effects;
            CHECK(real.own.isSubsetOf(declared.own));
            CHECK(std::ranges::includes(declared.ofParameters, real.ofParameters));
        }
    }
}

TEST_CASE("EffectInference: the programs of the repository lose no effect", "[frontend][effects]")
{
    auto count = 0;
    for (auto const& program: syntax::testing::corpus(ENDO_STRICT_TESTS_DIR))
    {
        INFO(program.name);
        auto const file = inferred(program.source);
        if (!file.diagnostics.empty())
            continue;
        ++count;
        auto const effects = inferEffects(file.file, {}, {}, Catalogue::builtIn(), {});
        CHECK(effects.notKnown.empty());
        CHECK(std::ranges::none_of(effects.mismatches, [](EffectMismatch const& each) {
            return each.kind == EffectMismatch::Kind::TooLarge;
        }));
        // What a program mentions, it mostly does. This finds an effect that gets lost on a way of which no
        // other test thinks.
        auto mentioned = endo::typedtree::EffectSet {};
        auto const add = [&](Target const& target) {
            auto const* const builtin = std::get_if<BuiltinRef>(&target);
            auto const* const function =
                builtin == nullptr ? nullptr : Catalogue::builtIn().findFunction(builtin->name);
            if (function != nullptr)
                for (auto const& arrow: function->effects.arrows)
                    mentioned = mentioned | arrow.own;
        };
        for (auto const& [node, target]: file.file.resolved.targets)
            add(target);
        for (auto const& [node, member]: file.file.members)
            add(member.function);
        CHECK(toString(mentioned - withImplied(effects.main.complete)) == "none");

        // Some functions that run a command are not called. What stands in a condition has no type.
        auto known = effects.main.complete;
        for (auto const& [node, body]: effects.bodies)
            known = known | body.complete;
        auto run = endo::typedtree::EffectSet {};
        auto const visit = [&](this auto const& self, auto const& node) -> void {
            if constexpr (std::is_same_v<std::remove_cvref_t<decltype(node)>, syntax::Expr>)
                if (auto const* const command = std::get_if<syntax::CommandExpr>(&node.node);
                    command != nullptr && file.file.typeOf.contains(node.id))
                    for (auto const& stage: command->stages)
                        if (auto const* const each = std::get_if<syntax::ProgramStage>(&stage))
                        {
                            auto const* const builtin = builtinCommandOf(*each);
                            run = run
                                  | (builtin != nullptr
                                         ? builtin->effects
                                         : endo::typedtree::EffectSet { endo::typedtree::Effect::Process });
                        }
            syntax::forEachChild(node, self);
        };
        for (auto const& statement: file.file.resolved.file.statements)
            visit(*statement);
        CHECK(toString(run - withImplied(known)) == "none");
    }
    CHECK(count > 1000);
}
