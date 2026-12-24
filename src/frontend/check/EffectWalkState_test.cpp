// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>
#include <vector>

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
        { "let count (xs: list<i64>) =\n"
          "    let n = ref 0\n"
          "    xs |> each (fun x -> n <- n.value + x)\n"
          "    n.value\n",
          "count",
          "none" },
        { "let count (xs: list<i64>) =\n"
          "    let n = ref 0\n"
          "    let add x = n <- n.value + x\n"
          "    xs |> each add\n"
          "    n.value\n",
          "count",
          "none" },
        // The other effects stay.
        { "let count (xs: list<i64>) =\n"
          "    let n = ref 0\n"
          "    xs |> each (fun x ->\n"
          "        n.value <- n.value + x\n"
          "        println x)\n"
          "    n.value\n",
          "count",
          "console" },
        // That of a local function, called in another place.
        { "let f () =\n"
          "    let next () =\n"
          "        let n = ref 0\n"
          "        n <- 1\n"
          "        n.value\n"
          "    let l = lazy (next ())\n"
          "    next () + force l\n",
          "f",
          "none" },
        { "let f = fun (x: i64) ->\n"
          "    let n = ref x\n"
          "    n <- 1\n"
          "    n.value\n",
          "f",
          "none" },
    });
}

TEST_CASE("EffectWalkState: a ref that others can reach is state", "[frontend][effects]")
{
    checkArrows({
        { "let counter () =\n    let n = ref 0\n    fun () -> n <- n.value + 1\n",
          "counter",
          "state; state" },
        { "let counter () =\n    let n = ref 0\n    let next () = n <- n.value + 1\n    next\n",
          "counter",
          "state; state" },
        { "let counter () =\n    let n = ref 0\n    [(fun () -> n <- n.value + 1)]\n",
          "counter",
          "state; state" },
        { "let id x = x\nlet counter () =\n    let n = ref 0\n    id (fun () -> n <- n.value + 1)\n",
          "counter",
          "state; state" },
        { "type Box<'a> = { content: 'a }\n"
          "let counter () =\n"
          "    let n = ref 0\n"
          "    { content = fun () -> n <- n.value + 1 }\n",
          "counter",
          "state; state" },
        { "let later () =\n"
          "    let n = ref 0\n"
          "    seq { yield (fun () -> n <- n.value + 1) }\n",
          "later",
          "state; state" },
        { "let bump (c: ref<i64>) = c <- c.value + 1\n", "bump", "state" },
        { "let f () =\n    let r = ref 0\n    let same = r\n    same.value\n", "f", "state" },
        { "let f () = [ref 1]\n", "f", "state" },
        { "let f () =\n    let r = ref 1\n    r\n", "f", "state" },
        { "let bump (c: ref<i64>) = c <- 1\nlet f () =\n    let r = ref 0\n    bump r\n", "f", "state" },
        { "let fresh () = [1; 2] |> map ref\n", "fresh", "state" },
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
        { "let f (r: ref<i64>) = $\"{r}\"\n", "f", "state" },
        { "let f (r: ref<i64>) = toText r\n", "f", "state" },
        { "let f (r: ref<i64>) = println r\n", "f", "console, state" },
        { "let f (r: ref<i64>) = r |> toText\n", "f", "state" },
        { "let f (r: ref<i64>) = toText (Some [(r, 1)])\n", "f", "state" },
        { "type C = { n: ref<i64> }\nlet f (c: C) = toText c\n", "f", "state" },
        { "type C =\n    | Empty\n    | Full of ref<i64>\nlet f (c: C) = $\"{c}\"\n", "f", "state" },
        { "let f (rs: list<ref<i64>>) = rs |> map toText\n", "f", "state" },
        { "let show x = toText x\nlet f (r: ref<i64>) = show r\n", "f", "state" },
        { "let f (r: ref<i64>) =\n    let show x = $\"{x}\"\n    show r\n", "f", "state" },
        // What it gives reads the ref as well.
        { "let later x = fun () -> toText x\nlet f (r: ref<i64>) = later r\n", "f", "state; state" },
        { "let later x = [fun () -> toText x]\nlet f (r: ref<i64>) = later r\n", "f", "state; state" },
        { "let f (r: ref<i64>) =\n    let later x = fun () -> toText x\n    later r\n", "f", "state; state" },
        { "let f () =\n    let n = ref 0\n    let show () = $\"{n}\"\n    show\n", "f", "state; state" },
        // Without the last argument, nothing is read.
        { "let show (a: str) x = toText x\nlet f = show \"a\"\nlet g (r: ref<i64>) = f r\n", "g", "state" },
        // Only its value, or no ref at all.
        { "let f (n: i64) = $\"{n}\"\n", "f", "none" },
        { "let f x = toText x\n", "f", "none" },
        { "let show x = toText x\nlet f (n: i64) = show n\n", "f", "none" },
        { "let f (n: i64) =\n    let r = ref n\n    $\"{r.value}\"\n", "f", "none" },
        // The text of these does not look into them.
        { "let f (g: unit -> ref<i64>) = $\"{g}\"\n", "f", "none; + 0" },
        { "let f (l: lazy<ref<i64>>) = $\"{l}\"\n", "f", "none" },
    });
    CHECK(mismatchesOf(analysed("let total = ref 0\nlet l = lazy $\"{total}\"\n"))
          == "2:17 Lazy given state allowed none\n");
    // A call back gets a function that reads it.
    CHECK(arrowsOf(analysed("let give x (k: (unit -> str) -> unit) = k (fun () -> toText x)\n"
                            "let f (r: ref<i64>) = give r\n"),
                   "f")
              .contains("state"));
    // Of a type that is too deep to look at all of it, the answer is yes.
    CHECK(
        arrowsOf(
            analysed("type T<'a> = { next: option<T<list<'a>>>; value: 'a }\nlet f (t: T<i64>) = toText t\n"),
            "f")
        == "state");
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
        { "type B<'a> = { v: 'a }\n"
          "let keep (g: unit -> i64) = { v = g }\n"
          "let f () =\n    let n = ref 0\n    keep (fun () -> n.value)\n",
          "f",
          "state; state" },
        { "let f () =\n"
          "    let n = ref 0\n"
          "    let rec a = fun i -> (if i == 0 then 0 else b (i - 1))\n"
          "    and b = fun i -> (if i == 0 then n.value else a (i - 1))\n"
          "    a\n",
          "f",
          "state; state" },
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

TEST_CASE("EffectWalkState: refs and what runs later", "[frontend][effects]")
{
    checkArrows({ { "let total (xs: list<i64>) = lazy {\n"
                    "    let acc = ref 0\n"
                    "    xs |> each (fun x -> acc <- acc.value + x)\n"
                    "    acc.value\n"
                    "}\n",
                    "total",
                    "none" } });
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
        { "let total = ref 0\ntotal <- 1\n", "none" },
        { "let total = ref 0\n[1; 2] |> each (fun x -> total <- total.value + x)\n", "none" },
        { "let mut n = 0\nn <- n + 1\n", "none" },
        { "let total = ref 0\nlet add = each (fun x -> total <- total.value + x)\n", "state" },
        { "let next = (let n = ref 0 in fun () -> n <- n.value + 1)\n", "state" },
        { "module M =\n    let total = ref 0\nM.total <- 1\n", "none" },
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
