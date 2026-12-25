// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <array>
#include <format>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>

#include <frontend/check/Endings.hpp>
#include <frontend/check/Library.hpp>
#include <frontend/check/ProcessorTime_testing.hpp>
#include <frontend/check/TestEndings.hpp>
#include <frontend/check/TestInference.hpp>

using namespace endo::frontend;
using namespace endo::frontend::testing;
using Catch::Matchers::Equals;

TEST_CASE("Endings: a function that passes on a part of its argument ends")
{
    check(std::to_array<Sample>({
        { .source = "let rec sum (xs: list<i64>): i64 =\n    match xs with\n    | [] -> 0\n    | h :: t -> h "
                    "+ sum t",
          .expected = "sum Shown" },
        { .source = "let rec revAcc (acc: list<i64>) (xs: list<i64>): list<i64> =\n    match xs with\n    | "
                    "[] -> acc\n"
                    "    | h :: t -> revAcc (h :: acc) t",
          .expected = "revAcc Shown" },
        { .source = "type T =\n    | Leaf\n    | Node of T * i64 * T\n"
                    "let rec size (t: T): i64 =\n    match t with\n    | Leaf -> 0\n"
                    "    | Node (l, v, r) -> size l + v + size r",
          .expected = "size Shown" },
        // Other names, a `let`, `as`, and a list with a fixed number of elements.
        { .source = "let rec f (xs: list<i64>): i64 =\n    let ys = xs\n    match ys with\n"
                    "    | [a; b] -> a + b\n    | _ :: (_ :: more as rest) -> f rest + f more\n    | _ -> 0",
          .expected = "f Shown" },
        // Two values in one `match`.
        { .source = "let rec both (xs: list<i64>) (ys: list<i64>): i64 =\n    match xs, ys with\n"
                    "    | x :: a, y :: b -> x * y + both a b\n    | _ -> 0",
          .expected = "both Shown" },
        // One of two lists gets shorter in each call, and the other one stays.
        { .source = "let rec merge (xs: list<i64>) (ys: list<i64>): list<i64> =\n    match xs with\n    | [] "
                    "-> ys\n"
                    "    | x :: a ->\n        match ys with\n        | [] -> xs\n"
                    "        | y :: b -> if x < y then x :: merge a ys else y :: merge xs b",
          .expected = "merge Shown" },
        // The list alone is enough.
        { .source =
              "let rec skip (count: i64) (xs: list<i64>): list<i64> =\n    match xs with\n    | [] -> []\n"
              "    | _ :: rest -> if count <= 0 then xs else skip (count - 1) rest",
          .expected = "skip Shown" },
        // A function in a function, which also uses what is around it.
        { .source =
              "let total (start: i64) (xs: list<i64>): i64 =\n    let rec go xs =\n        match xs with\n"
              "        | [] -> start\n        | h :: t -> h + go t\n    go xs",
          .expected = "go Shown" },
        // As a `fun`, in a pipe, and with some of the arguments in parentheses.
        { .source =
              "let rec f = fun (xs: list<i64>) ->\n    match xs with\n    | [] -> 0\n    | _ :: t -> t |> f",
          .expected = "f Shown" },
        { .source = "let rec f (a: i64) (xs: list<i64>): i64 =\n    match xs with\n    | [] -> a\n"
                    "    | _ :: t -> (f a) t + (t |> f a)",
          .expected = "f Shown" },
    }));
}

TEST_CASE("Endings: a list that is put together again is as large as before")
{
    check(std::to_array<Sample>({
        { .source = "let rec dedupe (xs: list<i64>): list<i64> =\n    match xs with\n"
                    "    | a :: b :: rest -> if a == b then dedupe (b :: rest) else a :: dedupe (b :: rest)\n"
                    "    | _ -> xs",
          .expected = "dedupe Shown" },
        { .source = "let rec merge (xs: list<i64>) (ys: list<i64>): list<i64> =\n    match xs, ys with\n"
                    "    | [], _ -> ys\n    | _, [] -> xs\n"
                    "    | x :: a, y :: b -> if x < y then x :: merge a (y :: b) else y :: merge (x :: a) b",
          .expected = "merge Shown" },
        // The whole list, another first element, another rest, and the wrong order.
        { .source = "let rec f (xs: list<i64>): i64 =\n    match xs with\n    | [] -> 0\n    | a :: r -> f "
                    "(a :: r)",
          .expected = "f NotShown" },
        { .source = "let rec f (xs: list<i64>): i64 =\n    match xs with\n    | a :: b :: r -> f (a :: r)\n  "
                    "  | _ -> "
                    "0",
          .expected = "f NotShown" },
        { .source =
              "let rec f (xs: list<i64>): i64 =\n    match xs with\n    | a :: b :: r -> f (a :: b :: r)\n"
              "    | _ -> 0",
          .expected = "f NotShown" },
        { .source =
              "let rec f (xs: list<i64>): i64 =\n    match xs with\n    | a :: b :: r -> f (b :: b :: r)\n"
              "    | _ -> 0",
          .expected = "f NotShown" },
        // Another name of the same kind.
        { .source = "let rec f (xs: list<i64>): i64 =\n    match xs with\n    | a :: b :: r ->\n        let "
                    "b = [1]\n"
                    "        let r = b\n        f (a :: r)\n    | _ -> 0",
          .expected = "f NotShown" },
        // Only one alternative has them behind each other.
        { .source = "let rec f (xs: list<i64>): i64 =\n    match xs with\n"
                    "    | ([_; b] as r) | (_ :: b :: r) -> f (b :: r)\n    | _ -> 0",
          .expected = "f NotShown" },
        { .source = "let rec f (xs: list<i64>): i64 =\n    match xs with\n"
                    "    | (_ :: b :: r) | ([_; b] as r) -> f (b :: r)\n    | _ -> 0",
          .expected = "f NotShown" },
    }));
}

TEST_CASE("Endings: a part of the argument arrives through another function")
{
    checkWithTree(std::to_array<Sample>({
        { .source = "let rec depth (t: Tree): i64 =\n    1 + (t.items |> map depth |> fold 0 max)",
          .expected = "depth Shown" },
        { .source = "let rec depth (t: Tree): i64 =\n    let ds = map depth t.items\n    1 + length ds",
          .expected = "depth Shown" },
        { .source =
              "let rec depth (t: Tree): i64 =\n    let mut n = 1\n    for c in t.items do\n        n <- n + "
              "depth c\n"
              "    n",
          .expected = "depth Shown" },
        { .source = "let rec depth (t: Tree): i64 = 1 + fold 0 max [for c in t.items -> depth c]",
          .expected = "depth Shown" },
        { .source = "let rec size (t: Tree): i64 = 1 + fold 0 (fun acc c -> acc + size c) t.items",
          .expected = "size Shown" },
        { .source =
              "let rec size (t: Tree): i64 =\n"
              "    t.items |> filter (fun c -> c.name != \"\") |> map size |> fold 1 (fun a b -> a + b)",
          .expected = "size Shown" },
        { .source = "let rec walk (t: Tree): unit = t.items |> each (walk _)", .expected = "walk Shown" },
        { .source = "let rec show (indent: i64) (t: Tree): unit =\n    println t.name\n"
                    "    t.items |> each (show (indent + 2))",
          .expected = "show Shown" },
        { .source = "let rec show (indent: i64) (t: Tree): unit =\n    println t.name\n"
                    "    t.items |> each (fun c -> show (indent + 2) c)",
          .expected = "show Shown" },
        // A list of lists, and a generic function of the program itself.
        { .source = "let rec depth (t: Tree): i64 =\n    [t.items] |> each (each (fun c -> ignore (depth "
                    "c)))\n    1",
          .expected = "depth NotShown" },
        { .source = "type Grid = { rows: list<list<Grid>> }\n"
                    "let rec walk (g: Grid): unit = g.rows |> each (each walk)",
          .expected = "walk Shown" },
        { .source = "let twice (f: 'a -> unit) (xs: list<'a>): unit =\n    each f xs\n    each f xs\n"
                    "let rec walk (t: Tree): unit = twice walk t.items",
          .expected = "walk Shown" },
        { .source = "type Chain = { next: option<Chain> }\n"
                    "let rec walk (c: Chain): i64 = c.next |> Option.map walk |> Option.defaultValue 0",
          .expected = "walk Shown" },
    }));
}

TEST_CASE("Endings: functions of modules, with a list of arguments, and in properties")
{
    auto const modules =
        exportsOf({ { .name = "Tools",
                      .source = "let twice (f: 'a -> unit) (xs: list<'a>): unit = each f (xs @ xs)" } });
    CHECK_THAT(endingsIn("import Tools\n" + std::string { Tree }
                             + "let rec walk (t: Tree): unit = Tools.twice walk t.items",
                         modules),
               Equals("walk Shown"));
    check(std::to_array<Sample>({
        { .source = "module Inner =\n    let rec f (xs: list<i64>): i64 =\n        match xs with\n        | "
                    "[] -> 0\n"
                    "        | _ :: t -> f t\nInner.f [1]",
          .expected = "f Shown" },
        { .source = "let rec f (xs: list<i64>) ...more =\n    match xs with\n    | [] -> length more\n"
                    "    | _ :: t -> f t \"a\" \"b\"",
          .expected = "f Shown" },
        // The rest is a new list in each call.
        { .source = "let rec f (n: i64) ...more =\n    match more with\n    | [] -> n\n    | x :: _ -> f n x",
          .expected = "f NotShown" },
        { .source = "let x with get () =\n    let rec down (n: i64): i64 = if n > 0 then down (n - 1) else "
                    "0\n    down "
                    "3",
          .expected = "down WaitsForProof" },
        // The inner function calls the outer one with what that one was given.
        { .source = "let rec f (xs: list<i64>): i64 =\n    let g () = f xs\n    g ()",
          .expected = "f NotShown" },
        { .source = "let rec f (xs: list<i64>): i64 =\n    let rec g (ys: list<i64>): i64 =\n        match "
                    "ys with\n"
                    "        | [] -> 0\n        | _ :: t -> f t + g t\n    g xs",
          .expected = "f NotShown, g Shown" },
    }));
}

TEST_CASE("Endings: a function that can get anything is not known to end")
{
    checkWithTree(std::to_array<Sample>({
        { .source = "let rec depth (t: Tree): unit = [t] |> each depth", .expected = "depth NotShown" },
        { .source = "let rec depth (t: Tree): unit = (t :: t.items) |> each depth",
          .expected = "depth NotShown" },
        { .source = "let rec depth (t: Tree): i64 = Some t |> Option.map depth |> Option.defaultValue 0",
          .expected = "depth NotShown" },
        // The lambda gets its own results, too.
        { .source = "let rec f (t: Tree): Tree =\n    match reduce (fun a b -> f a) t.items with\n    | Some "
                    "x -> x\n"
                    "    | None -> t",
          .expected = "f NotShown" },
        // Without the list, nobody knows what comes.
        { .source = "let rec f (t: Tree): unit =\n    let walk = each (fun (c: Tree) -> f c)\n    walk [t]",
          .expected = "f NotShown" },
        // The function that is given back can be called with anything.
        { .source = "let keep (f: 'a -> unit) (xs: list<'a>): 'a -> unit =\n    each f xs\n    f\n"
                    "let rec walk (t: Tree): unit = keep walk t.items t",
          .expected = "walk NotShown" },
        { .source = "let hold (f: 'a -> unit) (xs: list<'a>): list<('a -> unit)> = [f]\n"
                    "let rec walk (t: Tree): unit = hold walk t.items |> each (fun g -> g t)",
          .expected = "walk NotShown" },
        // What the callback of the callback is given comes from the caller.
        { .source = "let feed (f: 'a -> unit) (source: ('a -> unit) -> unit) (xs: list<'a>): unit =\n    "
                    "each f xs\n"
                    "    source f\n"
                    "let rec walk (t: Tree): unit = feed walk (fun give -> give t) t.items",
          .expected = "walk NotShown" },
        // A local function that is generic, but holds a value of the type of the outer one.
        { .source = "let rec walk (t: 'a) (kids: list<'a>): unit =\n"
                    "    let inner (f: 'a -> unit) (xs: list<'a>) = f t\n    inner (fun c -> walk c []) kids",
          .expected = "walk NotShown" },
        // Every argument that can give an `'a` counts, and all have to be parts of one parameter.
        { .source = "let give (g: 'a -> unit) (x: 'a) (xs: list<'a>): unit = g x\n"
                    "let rec f (t: Tree): unit = give f t t.items",
          .expected = "f NotShown" },
        { .source = "let both (g: 'a -> unit) (x: list<'a>) (xs: list<'a>): unit = each g x\n"
                    "let rec f (t: Tree) (u: Tree): unit = both (fun c -> f c u) u.items t.items",
          .expected = "f NotShown" },
        { .source = "let give (g: 'a -> unit) (xs: list<'a>) (x: 'a): unit = g x\n"
                    "let rec f (t: Tree): unit =\n    let h = give f t.items\n    h t",
          .expected = "f NotShown" },
        // A `seq` computes its elements.
        { .source = "type T = { kids: seq<T> }\nlet rec f (t: T): unit =\n    for c in t.kids do f c",
          .expected = "f NotShown" },
        // One alternative gives a part, the other one everything.
        { .source = "let rec f (xs: list<i64>): i64 =\n    match xs, xs with\n    | (ys, []) | (_ :: ys, _) "
                    "-> f ys",
          .expected = "f NotShown" },
        { .source = "let rec f (xs: list<i64>): i64 =\n    match xs with\n    | [] -> 0\n    | (_ :: ys) | "
                    "ys -> f ys",
          .expected = "f NotShown" },
    }));
    check(std::to_array<Sample>({
        { .source = "let rec f (xs: list<i64>): i64 = if isEmpty xs then 0 else f (tail xs)",
          .expected = "f NotShown" },
        { .source = "let rec f (xs: list<i64>): i64 = if isEmpty xs then 0 else f xs",
          .expected = "f NotShown" },
        { .source = "let rec f (xs: list<i64>): i64 =\n    let g = f\n    match xs with\n    | [] -> 0\n"
                    "    | _ :: t -> g t",
          .expected = "f NotShown" },
        { .source = "let rec sort2 (xs: list<i64>): list<i64> =\n    match xs with\n    | [] -> []\n"
                    "    | x :: rest -> sort2 (filter (_ < x) rest) @ [x] @ sort2 (filter (_ >= x) rest)",
          .expected = "sort2 NotShown" },
        // Through a ref, the nodes can stand in a circle.
        { .source = "gc type Node = { next: ref<option<Node>> }\nlet rec walk (n: Node): i64 =\n"
                    "    match n.next.value with\n    | None -> 0\n    | Some m -> 1 + walk m",
          .expected = "walk NotShown" },
        { .source = "type Node = { next: lazy<option<Node>> }\nlet rec walk (n: Node): i64 =\n"
                    "    match force n.next with\n    | None -> 0\n    | Some m -> 1 + walk m",
          .expected = "walk NotShown" },
        { .source =
              "let rec f (xs: list<i64>): i64 =\n    let mut ys = xs\n    match ys with\n    | [] -> 0\n"
              "    | _ :: t ->\n        ys <- t\n        f ys",
          .expected = "f NotShown" },
        // What a variable was at first says nothing.
        { .source = "let rec f (xs: list<i64>): i64 =\n    match xs with\n    | [] -> 0\n    | _ :: r ->\n"
                    "        let mut ys = r\n        ys <- xs\n        f ys",
          .expected = "f NotShown" },
        // A part of another parameter.
        { .source = "let rec f (a: list<i64>) (b: list<i64>): i64 =\n    match a with\n    | [] -> 0\n"
                    "    | _ :: r -> f b r",
          .expected = "f NotShown" },
        // The argument changes its place, so nothing gets smaller.
        { .source = "let rec f (a: list<i64>) (b: list<i64>): i64 = if isEmpty a then 0 else f b a",
          .expected = "f NotShown" },
        // Each of two calls makes another list smaller and the other one new.
        { .source = "let rec f (a: list<i64>) (b: list<i64>): i64 =\n    match a, b with\n"
                    "    | _ :: x, _ :: y -> f x (1 :: b) + f (1 :: a) y\n    | _ -> 0",
          .expected = "f NotShown" },
        { .source = "let rec f () = f ()", .expected = "f NotShown" },
    }));
}

TEST_CASE("Endings: a number that counts waits for a proof")
{
    check(std::to_array<Sample>({
        { .source = "let rec factorial (n: i64) (acc: i64): i64 = if n <= 1 then acc else factorial (n - 1) "
                    "(acc * n)",
          .expected = "factorial WaitsForProof" },
        { .source = "let rec fib (n: i64): i64 =\n    match n with\n    | 0 -> 0\n    | 1 -> 1\n"
                    "    | _ -> fib (n - 1) + fib (n - 2)",
          .expected = "fib WaitsForProof" },
        { .source = "let rec ack (m: i64) (n: i64): i64 =\n    if m == 0 then n + 1\n    elif n == 0 then "
                    "ack (m - 1) "
                    "1\n"
                    "    else ack (m - 1) (ack m (n - 1))",
          .expected = "ack WaitsForProof" },
        { .source = "let rec count (n: bigint) (i: bigint): unit = if i < n then count n (i + 1)",
          .expected = "count WaitsForProof" },
        { .source =
              "let rec f (n: i64): i64 =\n    match () with\n    | _ when n > 0 -> f (n - 1)\n    | _ -> 0",
          .expected = "f WaitsForProof" },
        { .source = "let rec f (n: i64): i64 = if n < 0 then f (n - 1) else f (n + 1)",
          .expected = "f NotShown" },
        { .source = "let rec f (n: i64): i64 = f (n - 1)", .expected = "f NotShown" },
        { .source = "let rec f (n: i64): i64 = if n > 0 then f (n - 0) else 0", .expected = "f NotShown" },
        { .source = "let rec f (n: f64): f64 = if n > 0.0 then f (n - 1.0) else n",
          .expected = "f NotShown" },
        { .source = "let rec collatz (n: i64): i64 =\n    if n == 1 then 0\n    elif n % 2 == 0 then collatz "
                    "(n / 2)\n"
                    "    else collatz (3 * n + 1)",
          .expected = "collatz NotShown" },
    }));
}

TEST_CASE("Endings: a function that counts away from its bound does not end")
{
    check(std::to_array<Sample>({
        // The right way and the wrong one, for each comparison and both orders of the operands.
        { .source = "let rec f (n: i64): i64 = if n > 0 then f (n - 1) else 0",
          .expected = "f WaitsForProof" },
        { .source = "let rec f (n: i64): i64 = if n > 0 then f (n + 1) else 0", .expected = "f NotShown" },
        { .source = "let rec f (n: i64): i64 = if n >= 0 then f (n - 1) else 0",
          .expected = "f WaitsForProof" },
        { .source = "let rec f (n: i64): i64 = if n >= 0 then f (n + 1) else 0", .expected = "f NotShown" },
        { .source = "let rec f (n: i64): i64 = if n < 9 then f (n + 1) else 0",
          .expected = "f WaitsForProof" },
        { .source = "let rec f (n: i64): i64 = if n < 9 then f (n - 1) else 0", .expected = "f NotShown" },
        { .source = "let rec f (n: i64): i64 = if n <= 9 then f (n + 1) else 0",
          .expected = "f WaitsForProof" },
        { .source = "let rec f (n: i64): i64 = if n <= 9 then f (n - 1) else 0", .expected = "f NotShown" },
        { .source = "let rec f (n: i64): i64 = if 9 > n then f (n + 1) else 0",
          .expected = "f WaitsForProof" },
        { .source = "let rec f (n: i64): i64 = if 9 > n then f (n - 1) else 0", .expected = "f NotShown" },
        { .source = "let rec f (n: i64): i64 = if 0 <= n then f (n + 1) else 0", .expected = "f NotShown" },
        // The opposite holds in the `else`, behind `!`, and for the next `elif`.
        { .source = "let rec f (n: i64): i64 = if n <= 0 then 0 else f (n - 1)",
          .expected = "f WaitsForProof" },
        { .source = "let rec f (n: i64): i64 = if n <= 0 then 0 else f (n + 1)", .expected = "f NotShown" },
        { .source = "let rec f (n: i64): i64 = if !(n <= 0) then f (n + 1) else 0",
          .expected = "f NotShown" },
        { .source = "let rec f (n: i64) (b: bool): i64 = if n <= 0 then 0 elif b then f (n + 1) b else 0",
          .expected = "f NotShown" },
        { .source = "let rec f (n: i64) (b: bool): i64 = if n <= 0 || b then 0 else f (n + 1) b",
          .expected = "f NotShown" },
        { .source = "let rec f (n: i64) (b: bool): i64 = if n > 0 && b then f (n - 1) b else 0",
          .expected = "f WaitsForProof" },
        // One of two bounds is enough.
        { .source = "let rec f (n: i64): i64 = if n > 0 && n < 9 then f (n + 1) else 0",
          .expected = "f WaitsForProof" },
        // `==` and `!=` do not tell a direction.
        { .source = "let rec f (n: i64): i64 = if n == 9 then 0 else f (n + 1)",
          .expected = "f WaitsForProof" },
        { .source = "let rec f (n: i64): i64 = if n != 9 then f (n - 1) else 0",
          .expected = "f WaitsForProof" },
        // The `match` itself tells nothing if every pattern fits.
        { .source =
              "let rec f (n: i64): i64 =\n    match n with\n    | x when x > 0 -> f (n + 1)\n    | _ -> 0",
          .expected = "f NotShown" },
        { .source =
              "let rec f (n: i64): i64 =\n    match n with\n    | x when x <= 0 -> 0\n    | _ -> f (n + 1)",
          .expected = "f NotShown" },
        { .source =
              "let rec f (n: i64): i64 =\n    match n > 0 with\n    | true -> f (n + 1)\n    | false -> 0",
          .expected = "f NotShown" },
        // A guard in front also decides about the arms behind it.
        { .source = "let rec f (n: i64) (b: bool): i64 =\n    match b with\n    | _ when n <= 0 -> 0\n"
                    "    | true -> f (n - 1) b\n    | false -> 0",
          .expected = "f WaitsForProof" },
        // Both limits allow both directions, but together they never end.
        { .source = "let rec f (n: i64) (b: bool): i64 =\n    if n == 5 then 0 elif b then f (n - 1) false "
                    "else f (n + "
                    "1) "
                    "true",
          .expected = "f NotShown" },
        // The condition does not decide about the call.
        { .source = "let rec f (n: i64): i64 =\n    if n > 0 then println n\n    f (n - 1)",
          .expected = "f NotShown" },
        // Numbers without a sign are never below 0, and no number is above the largest one.
        { .source = "let rec f (n: u32): u32 = if n > 0 then f (n - 1) else 0",
          .expected = "f WaitsForProof" },
        { .source = "let rec f (n: u32): u32 = if n > 0 then f (n + 1) else 0", .expected = "f NotShown" },
        { .source = "let rec f (n: u32): u32 = if n >= 0 then f (n - 1) else 0", .expected = "f NotShown" },
        { .source = "let rec f (n: u32): u32 = if n < 0 then 0 else f (n - 1)", .expected = "f NotShown" },
        { .source = "let rec f (n: u8): u8 = if n <= 255 then f (n + 1) else 0", .expected = "f NotShown" },
        { .source = "let rec f (n: i8): i8 = if n >= -128 then f (n - 1) else 0", .expected = "f NotShown" },
    }));
}

TEST_CASE("Endings: what stands in front of a && or || decides like a condition")
{
    check(std::to_array<Sample>({
        { .source = "let rec f (n: i64): bool = n == 0 || f (n - 1)", .expected = "f WaitsForProof" },
        { .source = "let rec f (n: i64): bool = n > 0 && f (n - 1)", .expected = "f WaitsForProof" },
        { .source = "let rec f (n: i64): bool = n <= 0 || f (n - 1)", .expected = "f WaitsForProof" },
        { .source = "let rec f (n: i64): bool = n > 0 || f (n - 1)", .expected = "f NotShown" },
        { .source = "let rec f (n: i64): bool = n > 0 && f (n + 1)", .expected = "f NotShown" },
        { .source = "let rec f (n: i64): bool = f (n - 1) || n == 0", .expected = "f NotShown" },
        { .source = "let rec f (n: i64): bool = f (n - 1) && n > 0", .expected = "f NotShown" },
        { .source = "let rec f (n: i64) (b: bool): bool = n > 0 && b && f (n - 1) b",
          .expected = "f WaitsForProof" },
    }));
}

TEST_CASE("Endings: where one of two conditions is enough, both have to limit a number")
{
    check(std::to_array<Sample>({
        { .source = "let rec f (n: i64) (k: bool): i64 = if n > 0 || k then f (n - 1) k else 0",
          .expected = "f NotShown" },
        { .source = "let rec f (n: i64) (k: bool): i64 = if k || n > 0 then f (n - 1) k else 0",
          .expected = "f NotShown" },
        { .source = "let rec f (n: i64): i64 = if n > 0 || true then f (n - 1) else 0",
          .expected = "f NotShown" },
        { .source = "let rec f (n: i64) (m: i64): i64 = if n > 0 || m > 0 then f (n - 1) m else 0",
          .expected = "f NotShown" },
        { .source = "let rec f (n: i64) (k: bool): i64 = if n <= 0 && k then 0 else f (n - 1) k",
          .expected = "f NotShown" },
        { .source = "let rec f (n: i64) (k: bool): i64 = if !(n <= 0 && k) then f (n - 1) k else 0",
          .expected = "f NotShown" },
        { .source =
              "let rec f (n: i64) (k: bool): i64 =\n    match n > 0 || k with\n    | true -> f (n - 1) k\n"
              "    | false -> 0",
          .expected = "f NotShown" },
        { .source = "let rec f (n: i64) (k: bool): bool = (n > 0 || k) && f (n - 1) k",
          .expected = "f NotShown" },
        { .source = "let rec f (n: i64) (k: bool): i64 = if n > 0 || k then g (n - 1) k else 0\n"
                    "and g (n: i64) (k: bool): i64 = f n k",
          .expected = "f NotShown, g NotShown" },
        // On the same side, or on every side.
        { .source = "let rec f (n: i64) (m: i64): i64 = if n > 0 || n > m then f (n - 1) m else 0",
          .expected = "f WaitsForProof" },
        { .source = "let rec f (n: i64): i64 = if n == 0 || n > 5 then f (n - 1) else 0",
          .expected = "f WaitsForProof" },
        { .source = "let rec f (n: i64): i64 = if n == 0 || n > 5 then f (n + 1) else 0",
          .expected = "f NotShown" },
        { .source = "let rec f (n: i64): i64 = if n < 0 || n > 9 then f (n - 1) else 0",
          .expected = "f NotShown" },
        // `&&` in `||`, and the other way round.
        { .source = "let rec f (n: i64) (k: bool): i64 = if n > 0 && k || n > 3 then f (n - 1) k else 0",
          .expected = "f WaitsForProof" },
        { .source = "let rec f (n: i64) (k: bool): i64 = if n > 0 && k || k then f (n - 1) k else 0",
          .expected = "f NotShown" },
        { .source = "let rec f (n: i64) (k: bool): i64 = if (n > 0 || k) && n > 1 then f (n - 1) k else 0",
          .expected = "f WaitsForProof" },
        { .source = "let rec f (n: i64) (k: bool): i64 = if (n > 0 || k) && n < 9 then f (n - 1) k else 0",
          .expected = "f NotShown" },
    }));
}

TEST_CASE("Endings: behind an arm of a match, either its pattern or its guard was wrong")
{
    check(std::to_array<Sample>({
        { .source = "let rec f (n: i64) (b: bool): i64 =\n    match b with\n    | true when n <= 0 -> 0\n"
                    "    | _ -> f (n - 1) b",
          .expected = "f NotShown" },
        { .source = "let rec f (n: i64) (b: bool): i64 =\n    match n with\n    | 0 when b -> 0\n"
                    "    | _ -> f (n - 1) b",
          .expected = "f NotShown" },
        { .source = "let rec f (n: i64) (m: i64): i64 =\n    match n with\n    | 0 when n < m -> 0\n"
                    "    | _ -> f (n - 1) m",
          .expected = "f WaitsForProof" },
        // A tuple does not fit if one of its elements does not.
        { .source = "let rec f (n: i64) (b: bool): i64 =\n    match n, b with\n    | 0, true -> 0\n"
                    "    | _ -> f (n - 1) b",
          .expected = "f NotShown" },
        { .source = "let rec f (n: i64) (b: bool): i64 =\n    match n, b with\n    | _, true -> 0\n"
                    "    | _ -> f (n - 1) b",
          .expected = "f NotShown" },
        { .source = "let rec f (n: i64) (b: bool): i64 =\n    match n, b with\n    | 0, _ -> 0\n"
                    "    | _ -> f (n - 1) b",
          .expected = "f WaitsForProof" },
        { .source =
              "let rec f (n: i64) (b: bool): i64 =\n    match n, b with\n    | (0, _) | (_, true) -> 0\n"
              "    | _ -> f (n - 1) b",
          .expected = "f WaitsForProof" },
        { .source = "let rec f (n: i64) (b: bool): i64 =\n    match n, b with\n"
                    "    | (0, _) | (_, true) -> f (n - 1) b\n    | _ -> 0",
          .expected = "f NotShown" },
        { .source =
              "let rec f (n: i64) (b: bool): i64 =\n    match n, b with\n    | x, true when x <= 0 -> 0\n"
              "    | _ -> f (n - 1) b",
          .expected = "f NotShown" },
        { .source = "let rec f (n: i64) (b: bool): i64 =\n    match n, b with\n    | x, _ when x <= 0 -> 0\n"
                    "    | _ -> f (n - 1) b",
          .expected = "f WaitsForProof" },
    }));
}

TEST_CASE("Endings: a loop that counts away from its bound does not end")
{
    check(std::to_array<Sample>({
        { .source = "let mut i = 0\nwhile i < 5 do i <- i - 1", .expected = "while NotShown" },
        { .source = "let mut i = 0\nwhile i <= 5 do i <- i - 1", .expected = "while NotShown" },
        { .source = "let mut i = 0\nwhile i <= 5 do i <- i + 1", .expected = "while WaitsForProof" },
        { .source = "let mut i = 9\nwhile i > 5 do i <- i + 1", .expected = "while NotShown" },
        { .source = "let mut i = 9\nwhile i >= 5 do i <- i + 1", .expected = "while NotShown" },
        { .source = "let mut i = 9\nwhile i >= 5 do i <- i - 1", .expected = "while WaitsForProof" },
        { .source = "let mut i = 0\nwhile 5 > i do i <- i + 1", .expected = "while WaitsForProof" },
        { .source = "let mut i = 0\nwhile 5 > i do i <- i - 1", .expected = "while NotShown" },
        { .source = "let mut i = 0\nwhile !(i >= 5) do i <- i + 1", .expected = "while WaitsForProof" },
        { .source = "let mut i = 0\nwhile !(i >= 5) do i <- i - 1", .expected = "while NotShown" },
        { .source = "let mut i = 0\nwhile i != 5 do i <- i - 1", .expected = "while WaitsForProof" },
        { .source = "let mut i = 0\nwhile i < 5 do i <- i + 0", .expected = "while NotShown" },
        { .source = "let i = ref 0\nwhile i.value < 5 do i <- i.value - 1", .expected = "while NotShown" },
        { .source = "let mut i: u32 = 9\nwhile i > 0 do i <- i - 1", .expected = "while WaitsForProof" },
        { .source = "let mut i: u32 = 9\nwhile i >= 0 do i <- i - 1", .expected = "while NotShown" },
        { .source = "let mut i: u32 = 9\nwhile 0 <= i do i <- i - 1", .expected = "while NotShown" },
    }));
}

TEST_CASE("Endings: a written measure waits for a proof")
{
    check(std::to_array<Sample>({
        { .source = "let rec gcd (a: i64) (b: i64): i64 = if b == 0 then a else gcd b (a % b)",
          .expected = "gcd NotShown (b)" },
        { .source =
              "let rec gcd (a: i64) (b: i64): i64\n    decreases b\n  = if b == 0 then a else gcd b (a % b)",
          .expected = "gcd WaitsForProof" },
        { .source = "let rec half (n: i64): i64 = if n == 0 then 0 else 1 + half (n / 2)",
          .expected = "half NotShown (n)" },
        { .source = "let rec half (n: i64): i64\n    decreases n\n  = if n == 0 then 0 else 1 + half (n / 2)",
          .expected = "half WaitsForProof" },
        { .source = "let rec search (lo: i64) (hi: i64): i64 =\n    let mid = lo + (hi - lo) / 2\n"
                    "    if hi <= lo then lo elif mid > 5 then search lo mid else search (mid + 1) hi",
          .expected = "search NotShown" },
        { .source = "let rec search (lo: i64) (hi: i64): i64\n    decreases hi - lo\n  =\n"
                    "    let mid = lo + (hi - lo) / 2\n"
                    "    if hi <= lo then lo elif mid > 5 then search lo mid else search (mid + 1) hi",
          .expected = "search WaitsForProof" },
        { .source =
              "let rec sort2 (xs: list<i64>): list<i64>\n    decreases length xs\n  =\n    match xs with\n"
              "    | [] -> []\n"
              "    | x :: rest -> sort2 (filter (_ < x) rest) @ [x] @ sort2 (filter (_ >= x) rest)",
          .expected = "sort2 WaitsForProof" },
        // What a call changes behind a ref.
        { .source = "let rec drain (q: ref<list<i64>>): unit\n    decreases length q.value\n  =\n"
                    "    match q.value with\n    | [] -> ()\n    | _ :: rest ->\n        q <- rest\n        "
                    "drain q",
          .expected = "drain WaitsForProof" },
    }));
}

TEST_CASE("Endings: a measure has to name something that changes")
{
    constexpr auto Hint = std::string_view { " -> name what gets smaller, or write: uses diverge\n" };
    auto const call = std::format("nothing in this 'decreases' changes from one call to the next{}", Hint);
    auto const round = std::format("nothing in this 'decreases' changes from one round to the next{}", Hint);
    CHECK_THAT(endingsIn("let rec f (n: i64): i64\n    decreases 0\n  = if n == 0 then 0 else f (n - 1)"),
               Equals("f WaitsForProof\n2:5 " + call));
    // In a type that is too large to look through, there can be a ref.
    CHECK_THAT(endingsIn("type T<'a> = { next: option<T<list<'a>>>; value: 'a }\n"
                         "let rec f (t: T<i64>) (n: i64): i64\n    decreases t\n"
                         "  = if n == 0 then 0 else f t (n - 1)"),
               Catch::Matchers::Equals("f WaitsForProof"));
    CHECK_THAT(endingsIn("let rec f (xs: list<i64>) (n: i64): i64\n    decreases xs\n"
                         "  = if n == 0 then 0 else f xs (n - 1)"),
               Equals("f WaitsForProof\n2:5 " + call));
    CHECK_THAT(endingsIn("let n = 5\nlet mut i = 0\nwhile i < n do\n    decreases n\n    i <- i + 1"),
               Equals("while WaitsForProof\n4:5 " + round));
    CHECK_THAT(endingsIn("let rec f (n: i64): i64\n    decreases n\n  = g n\nand g (n: i64): i64\n"
                         "    decreases n\n  = f n"),
               Equals("f WaitsForProof, g WaitsForProof\n2:5 " + call + "5:5 " + call));

    // One call of the circle passes `n` on, and the other one makes it smaller.
    CHECK_THAT(endingsIn("let rec f (n: i64): i64\n    decreases n\n  = if n == 0 then 0 else g n\n"
                         "and g (n: i64): i64\n    decreases n\n  = f (n - 1)"),
               !Catch::Matchers::ContainsSubstring("decreases"));
    // Two parameters change their places on the way round, or one gets the value of the other.
    for (auto const* const calls: { "g b a else 0", "g b b else 0" })
    {
        CAPTURE(calls);
        CHECK_THAT(
            endingsIn(std::format("let rec f (a: i64) (b: i64): i64\n    decreases a\n  = if a > b then {}\n"
                                  "and g (x: i64) (y: i64): i64\n    decreases x\n  = f x y",
                                  calls)),
            Equals("f WaitsForProof, g WaitsForProof"));
    }
    CHECK_THAT(endingsIn("let rec f (a: i64) (b: i64): i64\n    decreases a\n  = if a > b then g a a else 0\n"
                         "and g (x: i64) (y: i64): i64\n    decreases y\n  = f x y"),
               Equals("f WaitsForProof, g WaitsForProof\n2:5 " + call));
    // A call in the body changes what is in the ref.
    CHECK_THAT(
        endingsIn("let pop (q: ref<list<i64>>): unit = q <- tail q.value\nlet queue = ref [1; 2]\n"
                  "while not (isEmpty queue.value) do\n    decreases length queue.value\n    pop queue"),
        Equals("while WaitsForProof"));
    CHECK_THAT(endingsIn("let mut i = 5\nwhile i > 0 do\n    decreases i\n    i <- i / 2"),
               Equals("while WaitsForProof"));
    // A function changes the variable.
    CHECK_THAT(
        endingsIn("let mut i = 5\nlet step () = i <- i - 1\nwhile i > 0 do\n    decreases i\n    step ()"),
        Equals("while WaitsForProof"));
}

TEST_CASE("Endings: what a seq gives is computed on demand")
{
    check(std::to_array<Sample>({
        { .source = "let rec from (n: i64): seq<i64> = seq {\n    yield n\n    yield! from (n + 1)\n}",
          .expected = "" },
        { .source = "let f (n: i64): i64 = n\nf 1", .expected = "" },
        // Two functions of which only one calls the other.
        { .source = "let rec f (n: i64): i64 = g n\nand g (n: i64): i64 = n", .expected = "" },
        // A `lazy` may run at once.
        { .source = "let rec f (n: i64): i64 = force (lazy (f n))", .expected = "f NotShown" },
    }));
}

TEST_CASE("Endings: a loop that counts waits for a proof")
{
    check(std::to_array<Sample>({
        { .source = "let mut i = 0\nwhile i < 5 do i <- i + 1", .expected = "while WaitsForProof" },
        { .source = "let f (ok: bool) =\n    let mut x = 9\n    while x > 0 && ok do\n        x <- x - 2",
          .expected = "while WaitsForProof" },
        { .source = "let i = ref 0\nwhile i.value < 5 do i <- i.value + 1",
          .expected = "while WaitsForProof" },
        { .source = "let f () =\n    let i = ref 0\n    while 5 > i.value do\n        println i.value\n"
                    "        i <- i.value + 1",
          .expected = "while WaitsForProof" },
        // A `break` only ends it earlier, and a second step goes in the same direction.
        { .source = "let mut i = 0\nwhile i < 5 do\n    if i == 3 then i <- i + 1\n    i <- i + 1\n    if i "
                    "== 4 then "
                    "break",
          .expected = "while WaitsForProof" },
        // Each branch counts.
        { .source = "let mut i = 0\nwhile i < 9 do\n    if i == 3 then i <- i + 1 else i <- i + 2",
          .expected = "while WaitsForProof" },
        { .source = "let mut i = 0\nwhile i < 9 do\n    println i\n    match i with\n    | 3 -> i <- i + 1\n"
                    "    | 4 ->\n        println 4\n        i <- i + 2\n    | _ -> i <- i + 3",
          .expected = "while WaitsForProof" },
        { .source =
              "let mut i = 0\nwhile i < 9 do\n    if i == 3 then\n        i <- i + 1\n        continue\n"
              "    else i <- i + 2",
          .expected = "while WaitsForProof" },
        // A `continue` of another loop.
        { .source = "let mut i = 0\nwhile i < 9 do\n    for k in 1..3 do\n        if k == 2 then continue\n"
                    "    i <- i + 1",
          .expected = "while WaitsForProof" },
        // Two loops.
        { .source = "let mut i = 0\nwhile i < 5 do\n    let mut j = 0\n    while j < i do\n        j <- j + "
                    "1\n    i "
                    "<- i + 1",
          .expected = "while WaitsForProof, while WaitsForProof" },
    }));
}

TEST_CASE("Endings: any other loop is not known to end")
{
    check(std::to_array<Sample>({
        { .source = "while true do println 1", .expected = "while NotShown" },
        { .source = "let mut n = 9\nwhile n != 1 do\n    if n % 2 == 0 then n <- n / 2 else n <- 3 * n + 1",
          .expected = "while NotShown" },
        { .source = "let mut x = 9\nwhile x > 0 do x <- x / 2", .expected = "while NotShown (x)" },
        { .source = "let mut i = 0\nwhile i < 5 do\n    if i != 3 then i <- i + 1",
          .expected = "while NotShown" },
        { .source = "let mut i = 0\nwhile i < 5 do\n    if i == 3 then continue\n    i <- i + 1",
          .expected = "while NotShown" },
        // The head of a loop further inside belongs to the outer one.
        { .source = "let mut i = 0\nwhile i < 9 do\n    for k in (if i == 3 then { continue; [1] } else [1]) "
                    "do ()\n"
                    "    i <- i + 1",
          .expected = "while NotShown" },
        { .source = "let mut i = 0\nwhile i < 9 do\n    while (if i == 3 then { continue; false } else "
                    "false) do ()\n"
                    "    i <- i + 1",
          .expected = "while NotShown, while NotShown" },
        // The condition of an `if` can go on with the next round, too.
        { .source = "let mut i = 0\nwhile i < 9 do\n    if (if i == 3 then { continue; true } else true) "
                    "then i <- i + "
                    "1 "
                    "else i <- i + 2",
          .expected = "while NotShown" },
        { .source =
              "let mut i = 0\nwhile i < 9 do\n    match i with\n    | 3 -> i <- i + 1\n    | _ -> println i",
          .expected = "while NotShown" },
        // One branch does not count, or it counts something else, or in the other direction.
        { .source =
              "let mut i = 0\nwhile i < 9 do\n    if i == 3 then i <- i + 1 elif i == 4 then i <- i + 2",
          .expected = "while NotShown" },
        { .source =
              "let mut i = 0\nlet mut j = 0\nwhile i < 9 do\n    if i == 3 then i <- i + 1 else j <- j + 1",
          .expected = "while NotShown" },
        { .source = "let mut i = 0\nwhile i < 9 do\n    if i == 3 then i <- i + 1 else i <- i - 1",
          .expected = "while NotShown" },
        { .source =
              "let mut i = 0\nwhile i < 9 do\n    match i with\n    | 3 -> println i\n    | _ -> i <- i + 1",
          .expected = "while NotShown" },
        { .source = "let mut i = 0\nwhile i < 9 do\n    if i == 3 then\n        if i > 1 then continue\n"
                    "        i <- i + 1\n    else i <- i + 2",
          .expected = "while NotShown" },
        { .source = "let mut i = 0\nwhile i < 5 do\n    i <- i + 1\n    i <- i - 1",
          .expected = "while NotShown" },
        { .source = "let mut i = 0\nlet mut j = 0\nwhile i < 5 do j <- j + 1", .expected = "while NotShown" },
        { .source = "let mut i = 0\nwhile i < 5 || true do i <- i + 1", .expected = "while NotShown" },
        { .source = "let mut i = 0.0\nwhile i < 5.0 do i <- i + 1.0", .expected = "while NotShown" },
        // The inner loop may not run at all.
        { .source = "let mut i = 0\nwhile i < 5 do\n    for _ in 1..i do\n        i <- i + 1",
          .expected = "while NotShown" },
        // A function changes the variable, too.
        { .source = "let mut i = 0\nlet reset () = i <- 0\nwhile i < 5 do\n    i <- i + 1\n    reset ()",
          .expected = "while NotShown" },
        { .source = "let f () =\n    let i = ref 0\n    let reset () = i <- 0\n    while i.value < 5 do\n"
                    "        i <- i.value + 1\n        reset ()",
          .expected = "while NotShown" },
        // Another name for the same ref, and one from outside.
        { .source = "let i = ref 0\nlet j = i\nwhile i.value < 5 do\n    i <- i.value + 1\n    j <- 0",
          .expected = "while NotShown" },
        { .source = "let f (i: ref<i64>) =\n    while i.value < 5 do\n        i <- i.value + 1",
          .expected = "while NotShown" },
        // The condition sets it back.
        { .source = "let mut i = 0\nwhile i < 5 && { i <- 0; true } do\n    i <- i + 1",
          .expected = "while NotShown" },
    }));
}

TEST_CASE("Endings: the functions of the library")
{
    for (auto const& [name, file]: builtInLibrary().files)
    {
        CAPTURE(name);
        auto reports = Reports {};
        auto const endings = findEndings(file, builtInLibrary().catalogue, {}, reports);
        CHECK(reports.count() == 0);
        auto others = std::string {};
        for (auto const& entry: std::views::split(textOf(file, endings), std::string_view { ", " }))
            if (auto const text = std::string_view { entry }; !text.empty() && !text.ends_with(" Shown"))
                others += std::format("{}\n", text);
        CHECK_THAT(
            others,
            Equals(name == "Prelude.endo" ? "replicateOnto WaitsForProof\nmergeAll WaitsForProof\n" : ""));
        CHECK(endings.functions.empty() == (name != "Prelude.endo"));
    }
}

TEST_CASE("Endings: long programs")
{
    auto calls = std::string { "let rec f (n: i64) (xs: list<i64>): i64 =\n    match xs with\n    | [] -> n\n"
                               "    | _ :: rest ->\n" };
    for (auto const index: std::views::iota(0, 2000))
        calls += std::format("        let x{} = f {} rest\n", index, index);
    calls += "        n\n";
    auto functions = std::string { "let f0 (n: i64): i64 = n\n" };
    for (auto const index: std::views::iota(1, 2000))
        functions += std::format("let f{} (n: i64): i64 = f{} n\n", index, index - 1);
    auto group = std::string { "let rec g0 (n: i64): i64 = g199 n\n" };
    for (auto const index: std::views::iota(1, 200))
        group += std::format("and g{} (n: i64): i64 = g{} n\n", index, index - 1);
    for (auto const& source: { calls, functions, group })
    {
        auto const result = inferred(source);
        REQUIRE(result.diagnostics.empty());
        auto reports = Reports {};
        auto const seconds =
            timeOf([&] { std::ignore = findEndings(result.file, Catalogue::builtIn(), {}, reports); });
        CHECK(seconds < 1.0);
    }
}
