// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <format>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

#include <frontend/check/Lending.hpp>
#include <frontend/check/Library.hpp>
#include <frontend/check/Reports.hpp>
#include <frontend/check/TestInference.hpp>

using namespace endo::frontend;
using testing::exportsOf;
using testing::inferredWith;

namespace
{

/// What stands in front of each sample, so that these begin in line 1.
constexpr auto Module = std::string_view { "own type T = { mut n: i64; s: str; inner: str }\n"
                                           "own type P = { mut a: T; mut b: T }\n"
                                           "let make (n: i64): T = { n = n; s = \"\"; inner = \"\" }\n"
                                           "let look (t: T): i64 = t.n\n"
                                           "let two (a: T) (b: T): i64 = a.n + b.n\n"
                                           "let take (t: own T): unit = ()\n"
                                           "let takeTwo (a: own T) (b: own T): unit = ()\n"
                                           "let takePair (p: own P): unit = ()\n"
                                           "let change (t: mut T): unit = ()\n"
                                           "let changeBy (t: mut T) (k: i64): unit = ()\n"
                                           "let swap (a: mut T) (b: mut T): unit = ()\n"
                                           "let changeAll (ts: mut list<T>): unit = ()\n"
                                           "own type C closed by C.close = { c: i64 }\n"
                                           "module C =\n    let close (c: own C): unit = ()\n"
                                           "let makeC (c: i64): C = { c = c }\n"
                                           "let lookC (c: C): i64 = c.c\n"
                                           "let takeC (c: own C): unit = ()\n"
                                           "let changeNumber (n: mut i64): unit = ()\n"
                                           "let run (f: unit -> unit): unit = f ()\n"
                                           "let withNew (f: own T -> unit): unit = f (make 1)\n" };

/// @return The messages about a program, each as `line: message`.
[[nodiscard]] std::string mistakesIn(std::string_view source)
{
    auto const imported = exportsOf({ { .name = "M", .source = Module } });
    auto const inferred = inferredWith(
        "import M\nopen M with (T, P, make, look, two, take, takeTwo, takePair, "
        "change, changeBy, swap, changeAll, run, withNew, C, makeC, lookC, takeC, changeNumber)\n"
            + std::string { source },
        imported);
    auto text = std::string {};
    for (auto const& each: inferred.diagnostics)
        text += std::format("not inferred: {}\n", each.message);
    auto reports = Reports {};
    auto others = Reports {};
    auto input = RuleInput { .file = inferred.file,
                             .catalogue = builtInLibrary().catalogue,
                             .imported = imported,
                             .part = nullptr,
                             .ownership = nullptr };
    auto const ownership = findOwnership(input, others);
    input.ownership = &ownership;
    std::ignore = findLendingMistakes(input, reports);
    auto diagnostics = Diagnostics { "t.endo" };
    std::move(reports).moveTo(diagnostics);
    for (auto const& each: diagnostics.all())
        text += std::format("{}: {}\n", each.range.line - 2, each.message);
    return text;
}

struct Refused
{
    std::string_view source;
    std::string_view message; ///< The start of one of the messages.
};

} // namespace

TEST_CASE("Lending: programs that are right")
{
    auto const source = GENERATE(values<std::string_view>({
        // Handing over
        "let f (t: own T) = take t",
        "let f (t: own T) =\n    let n = look t\n    take t\n    n",
        "let f (t: own T) = t",
        "let f () =\n    let t = make 1\n    let u = t\n    take u",
        "let f () =\n    let a = make 1\n    let b = make 2\n    takeTwo a b",
        "let f (t: own T) = Some t",
        "let f () =\n    let t = make 1\n    look t + look t",
        "let f () =\n    let t = make 1\n    two t t",
        "let f () = make 1 |> take",
        "let f (t: own T) = t |> take",
        // A new value in the place of the old one
        "let f () =\n    let mut t = make 1\n    take t\n    t <- make 2\n    take t",
        // A part of it
        "let f (p: own P) =\n    take p.a\n    take p.b",
        "let f (p: own P) =\n    let s = p.a.s\n    takePair p\n    s",
        // Lending for a change
        "let f () =\n    let mut t = make 1\n    change (mut t)\n    changeBy (mut t) (look t)\n    take t",
        "let f (t: mut T) = change (mut t)",
        "let f (p: mut P) = swap (mut p.a) (mut p.b)",
        "let f () =\n    let mut a = make 1\n    let mut b = make 2\n    swap (mut a) (mut b)",
        // The function starts when all arguments are there
        "let f () =\n    let mut t = make 1\n    changeBy (mut t) (look t + 1)",
        // A value without an owner is given as it is now.
        "let f () =\n    let mut n = 1\n    let add (a: mut i64) (b: i64) = a <- a + b\n    add (mut n) n",
        "let f () =\n    let mut t = make 1\n    changeBy (mut t) t.n\n    take t",
        R"(let f () =
    let mut xs = [1]
    let add (a: mut list<i64>) (b: list<i64>) = a <- a @ b
    add (mut xs) xs)",
        // The function in the argument has returned when the other one starts.
        R"(let f () =
    let mut n = 0
    let next () =
        n <- n + 1
        n
    let add (k: i64) =
        n <- n + k
        n
    add (next ()) + (next () |> add))",
        // A plain value can change while a pattern has names for its old one
        "let f () =\n    let mut n = 1\n    match n with\n    | m -> n <- m + 1",
        "let f () =\n    let mut ns = [1; 2]\n    for n in ns do\n        ns <- [n]",
        // Generic functions that change something, with plain values
        "let copy (a: mut 'a) (b: 'a) = a <- b\nlet f () =\n    let mut x = 1\n    copy (mut x) 2",
        R"(let push (a: mut list<'a>) (b: 'a) = a <- b :: a
let f () =
    let mut x = [1]
    push (mut x) 2)",
        "let swap2 (a: mut 'a) (b: mut 'a): unit =\n    let old = a\n    a <- b\n    b <- old",
        // Each way by itself
        "let f (t: own T) (b: bool) = if b then take t else take t",
        "let f (t: own T) (b: bool) = if b then take t",
        "let f (t: own T) (b: bool) =\n    if b then take t else ignore (look t)",
        "let f (t: own T) (n: i64) =\n    match n with\n    | 1 -> take t\n    | 2 -> ()\n    | _ -> take t",
        // A loop with its own values
        "let f () =\n    for i in [1..3] do\n        let t = make i\n        take t",
        "let f () =\n    let mut t = make 0\n    for i in [1..3] do\n        take t\n        t <- make i",
        "let f (t: own T) =\n    while true do\n        take t\n        break",
        "let f (ts: list<T>) =\n    for t in ts do\n        ignore (look t)",
        // Taken apart
        "let f (o: own option<T>) =\n    match o with\n    | Some t -> take t\n    | None -> ()",
        "let f (o: option<T>) =\n    match o with\n    | Some t -> look t\n    | None -> 0",
        "let f () =\n    match Some (make 1) with\n    | Some t -> take t\n    | None -> ()",
        "let f (a: own T) (b: own T) =\n    match (a, b) with\n    | (x, y) -> takeTwo x y",
        // Functions
        "let f () = withNew (fun (t: own T) -> ignore (look t))",
        "let f () = withNew (fun (t: own T) -> take t)",
        "let run2 (g: unit -> unit): unit = g ()\nlet f (t: T) = run2 (fun () -> ignore (look t))",
        // What is closed at the end of its name
        "let f () =\n    let c = makeC 1\n    ignore (lookC c)",
        "let f () =\n    match Some (makeC 1) with\n    | Some c -> ignore (lookC c)\n    | None -> ()",
        "let f () =\n    match Some (makeC 1) with\n    | Some c -> takeC c\n    | None -> ()",
        "let f () =\n    let (a, b) = (makeC 1, makeC 2)\n    takeC b",
        "let f () = takeC (makeC 1)",
        "let f () = Some (makeC 1)",
        // Functions that use names from outside
        "let f () =\n    let t = make 1\n    let g () = look t\n    g () + g ()",
        "let f (t: own T) = [1; 2] |> each (fun n -> ignore (look t + n))",
        "let t = make 1\nlet f () = look t\nignore (f ())",
        "let mut n = 1\nlet f () = n <- 2\nlet g = f",
        // Generic functions that only look
        "let f (ts: list<T>) = length ts",
        "let f (ts: list<T>) = ts |> each (fun t -> ignore (look t))",
        R"(let f (ts: list<T>) = ts |> each (fun t -> ignore (look t))
let g (ts: own list<T>) =
    f ts
    ts)",
        "let f (ts: list<T>) = each (fun t -> ignore (look t)) ts",
        "let f (ts: list<T>) = map look ts",
        "let count (xs: list<'a>): i64 = length xs\nlet f (ts: list<T>) = count ts",
        "let wrap (x: own 'a): option<'a> = Some x\nlet f (t: own T) = wrap t",
        "let f (xs: list<str>) = map Some xs",
        // What nobody owns
        "let f (s: str) =\n    let a = s\n    let b = s\n    (a, b, s)",
        "let f (xs: list<i64>) = xs @ xs",
        "let f (t: T) = t.s",
        "let f (t: T) = (t.n, t.s)",
        // Conditions only look.
        "let f () =\n    let t = make 1\n    assert look t == 1\n    take t",
        "let f (t: T): i64\n    requires t.n > 0\n    ensures result == t.n\n  = look t",
        "let f (t: mut T): unit\n    ensures t.n == old t.n\n  = change (mut t)",
        "let f (t: own T): unit\n    requires look t > 0\n  = take t",
        "let f (t: own T): unit\n    ensures old (look t) > 0\n  = take t",
        R"(let f (t: T) =
    let mut n = 3
    while n > 0 do
        invariant look t > 0
        decreases n
        n <- n - 1)",
        "let f (t: T) =\n    let g (n: i64): i64\n        requires n > t.n\n      = n\n    g 5",
        "type Small = i64 where self < 10\nlet f (t: T) = Small (look t)",
        // Out of a round, with nothing on its way
        R"(let f () =
    for i in [1..3] do
        let c = makeC i
        if i == 2 then break
        takeC c)",
        // Closing, once it is said
        R"(own type W closed by W.close = { c: C; m: i64 }
module W =
    let close (w: own W): unit =
        println $"closing {w.m}"
        let { c = _c; m = _ } = w
        ())",
        "let some (): option<C> = None\nlet f () = some () ?| makeC 1",
        // A function of a module, with the name of that in front
        "module N =\n    let t = make 1\n    let show (): i64 = look t\nignore (N.show ())",
        // Cleaning up
        R"(let f () =
    let t = make 1
    try
        ignore (look t)
    finally
        ignore (look t))",
    }));
    CAPTURE(source);
    CHECK_THAT(mistakesIn(source), Catch::Matchers::Equals(""));
}

TEST_CASE("Lending: programs that are refused")
{
    auto const [source, message] = GENERATE(values<Refused>({
        // Handed over is gone.
        { "let f (t: own T) =\n    take t\n    look t", "3: 't' was handed over in line 4" },
        { "let f (t: own T) =\n    take t\n    take t", "3: 't' was handed over in line 4" },
        { "let f (t: own T) = takeTwo t t", "1: 't' was handed over in line 3" },
        { "let f () =\n    let t = make 1\n    let u = t\n    look t", "4: 't' was handed over in line 5" },
        { "let f (t: own T) = (t, t)", "1: 't' was handed over in line 3" },
        { "let f (t: own T) =\n    let xs = [t]\n    look t", "3: 't' was handed over in line 4" },
        { "let f (t: own T) = (let _ = t |> take in look t)", "1: 't' was handed over in line 3" },
        { "let f (p: own P) =\n    take p.a\n    takePair p", "3: 'p.a' was handed over in line 4" },
        { "let f (p: own P) =\n    takePair p\n    look p.b", "3: 'p' was handed over in line 4" },
        // Lent is not kept.
        { "let f (t: T) = take t", "1: 't' is only lent to this function" },
        { "let f (t: T) = t", "1: 't' is only lent to this function" },
        { "let f (t: T) = Some t", "1: 't' is only lent to this function" },
        { "let f (t: mut T) = take t", "1: 't' is only lent to this function" },
        { "let f (p: P) = p.a", "1: 'p.a' is only lent to this function" },
        { "let f (o: option<T>) =\n    match o with\n    | Some t -> take t\n    | None -> ()",
          "3: 'o.Some' is only lent to this function" },
        { "let f (ts: own list<T>) = take ts[0]", "1: 'ts[]' is one of several" },
        { "let f (ts: own list<T>) =\n    for t in ts do\n        take t", "3: 'ts[]' is one of several" },
        // Many look, or one changes.
        { "let f () =\n    let mut t = make 1\n    swap (mut t) (mut t)", "3: nothing else can use 't'" },
        { "let f (ts: mut list<T>) = change (mut ts[0])", "1: 'ts[]' cannot be changed" },
        { "let f (p: mut P) (g: mut P -> T -> unit) = g (mut p) p.a",
          "1: 'p.a' cannot be changed or handed over while the same call looks at it" },
        { "let f (g: T -> mut T -> unit) =\n    let mut t = make 1\n    g t (mut t)",
          "3: 't' cannot be changed or handed over while the same call looks at it" },
        { "let f (t: own T) (g: T -> own T -> unit) = g t t",
          "1: 't' cannot be changed or handed over while the same call looks at it" },
        { "let f () =\n    let t = make 1\n    change (mut t)", "3: 't' cannot be changed" },
        { "let f (t: T) = change (mut t)", "1: 't' cannot be changed" },
        { "let f () =\n    let mut t = make 1\n    change t", "3: the function changes this argument" },
        { "let f () =\n    let mut t = make 1\n    look (mut t)",
          "3: the function does not change this argument" },
        { "let f () =\n    let mut t = make 1\n    let u = (mut t)\n    ()",
          "3: a value is lent with 'mut' only" },
        // Where ways meet
        { "let f (t: own T) (b: bool) =\n    if b then take t\n    look t",
          "3: 't' was handed over in line 4" },
        { "let f (t: own T) (n: i64) =\n    match n with\n    | 1 -> take t\n    | _ -> ()\n    take t",
          "5: 't' was handed over in line 5" },
        { "let f (t: own T) (b: bool) =\n    ignore (b && (let _ = take t in true))\n    look t",
          "3: 't' was handed over in line 4" },
        // Loops
        { "let f (t: own T) =\n    for i in [1..3] do\n        take t",
          "3: 't' is handed over here in each round" },
        { "let f (t: own T) =\n    while true do\n        ignore (look t)\n        take t",
          "3: 't' was handed over in line 6" },
        { "let f (t: own T) (b: bool) =\n    while true do\n        if b then\n            take t\n          "
          "  continue\n"
          "        break",
          "4: 't' is handed over here in each round" },
        { "let f (t: own T) (b: bool) =\n    while b do\n        take t\n        break\n    look t",
          "5: 't' was handed over in line 5" },
        { "let f (t: own T) = [for i in [1..3] -> take t]", "1: 't' is handed over here in each round" },
        // Ways out
        { "let f (t: own T) =\n    try\n        take t\n    finally\n        ignore (look t)",
          "5: 't' was handed over in line 5" },
        // Generic functions that keep
        { "let id x = x\nlet f (t: T) = id t", "2: the function can keep this value" },
        { "let f (ts: list<T>) = filter (fun t -> look t > 0) ts", "1: the function can keep this value" },
        { "let f (ts: list<T>) = map (fun t -> t) ts", "1: 't' is only lent to this function" },
        { "let f (ts: list<T>) = map Some ts", "1: this function can keep what it gets" },
        { "let wrap (x: own 'a) = (x, x)", "1: 'x' was handed over in line 3" },
        { "let f (t: T) = two t", "1: this waits for one more argument" },
        // Functions that can run more than once
        { "let f (t: own T) = run (fun () -> take t)", "1: 't' is from outside of this function" },
        { "let f (t: own T) = lazy (take t)", "1: 't' is from outside of this function" },
        { "let f (t: own T) =\n    let g () = take t\n    g ()", "2: 't' is from outside of this function" },
        { "let t = make 1\nlet f () = take t", "2: 't' is from outside of this function" },
        { "let t = make 1\ntake t\nignore (look t)", "3: 't' was handed over in line 4" },
        // What the first review found
        { "let both (a: own T) (n: i64): unit = take a\nlet f (t: own T) =\n    let g = both t\n    g 1",
          "3: this waits for one more argument" },
        { "let f (t: own T) =\n    let h (a: i64) (b: i64): i64 = look t + a + b\n    let g = h 1\n    g 2",
          "3: this uses 't', and can still be there" },
        { "let f () = (take _)", "1: '_' only looks at its value" },
        { "let late (a: T) (n: i64): i64 = look a + n\nlet f (t: own T) = (let _ = take t in 1) |> late t",
          "2: 't' was handed over in line 4" },
        { "let g (a: T) (b: own T): i64 = look a\nlet f (t: own T) (u: own T) = g (if true then t else u) t",
          "2: this can be one of several values with one owner" },
        { "let f (t: own T) =\n    try\n        ignore (look t)\n    finally\n        take t",
          "5: 't' cannot be handed over in a 'finally'" },
        { "let f (t: own T) =\n    match t with\n    | a when (let _ = take t in false) -> ()\n    | b -> "
          "ignore (look "
          "b)",
          "3: 't' cannot be handed over in a 'finally' or in the condition" },
        { "let f () =\n    let mut t = make 1\n    match t with\n    | y -> (let _ = t <- make 2 in ignore "
          "(look y))",
          "4: 't' cannot be changed while a pattern has names for it" },
        { "let f () =\n    let mut t = make 1\n    changeBy (mut t) (let _ = t <- make 2 in 1)",
          "3: nothing else can use 't' while the same call lends it" },
        { "let f (p: own (T, T)) =\n    take p.fst\n    take p.fst",
          "2: this is a part of a value with one owner" },
        { "let f () =\n    match make 1 with\n    | (x as y) -> take x",
          "3: a value with one owner can have only one name" },
        { "let f ((a, b): own (C, C)): unit = ()", "1: this parameter needs one name" },
        { "let f ((a, b): mut (i64, i64)): unit = ()", "1: this parameter needs one name" },
        { "let f (o: mut option<C>) = o <- None", "1: the value that 'o' has now has to be closed first" },
        { "let reset (x: mut 'a) (y: 'a): unit = x <- y\nlet f () =\n    let mut c = makeC 1\n"
          "    reset (mut c) (makeC 2)",
          "4: " },
        { "let f (n: mut i64) =\n    match n with\n    | m -> changeNumber (mut m)",
          "3: 'n' cannot be changed" },
        { "let t = make 1\nlet Size with\n    get () = look t",
          "2: a property cannot use a value with one owner" },
        // What the second review found
        { "let run2 (c: C): unit = ()\nlet f (t: own T) =\n    let look2 () = look t\n    take t\n"
          "    ignore (look2 ())",
          "5: this function uses 't', which was handed over in line 6" },
        { "let mut t = make 1\nlet renew (): i64 =\n    t <- make 2\n    1\nchangeBy (mut t) (renew ())",
          "5: nothing else can use 't' while the same call lends it" },
        { "let mut t = make 1\nlet renew (): i64 =\n    t <- make 2\n    1\nmatch t with\n"
          "| y -> ignore (renew () + look y)",
          "6: 't' cannot be changed while a pattern has names for it" },
        { "let f (t: own T) =\n    try\n        ignore (look t)\n    finally\n        match t with\n"
          "        | a -> take a",
          "6: 't' cannot be handed over in a 'finally'" },
        { "let mk (t: own T): i64 -> i64 = fun n -> n\nlet one (n: i64): i64 = n\n"
          "let f (t: own T) = mk t >> one",
          "3: a chain of functions can run more than once" },
        { "let dup (x: own 'a): ('a, 'a) =\n    let y = x\n    (y, y)", "3: 'y' was handed over" },
        { "let look2 (n: i64): i64 = n\nlet f (t: own T) = (let _ = take t in 1) |> (if look t == 1 then "
          "look2 else "
          "look2)",
          "2: 't' was handed over in line 4" },
        // What the third review found
        { "let mut t = make 1\nlet rec f (u: mut T) (n: i64): unit =\n    if n > 0 then f (mut t) (n - 1)\n"
          "    t <- make 2",
          "3: nothing else can use 't' while the same call lends it" },
        { "let renew (t: mut T) (n: i64): unit = t <- make n\nlet f () =\n    let mut t = make 1\n"
          "    (renew (mut t)) 2",
          "4: this waits for one more argument" },
        { "let steal (x: mut 'a): 'a = x\nlet f () =\n    let mut t = make 1\n    ignore (steal (mut t))",
          "4: a function that knows nothing about this value could give it to two owners" },
        { "let same (x: mut 'a) (y: 'a): unit = x <- y\nlet f (u: T) =\n    let mut t = make 1\n"
          "    same (mut t) u",
          "4: a function that knows nothing about this value could give it to two owners" },
        { "let twice (p: own ('a, 'a)): ('a, 'a) = (p.fst, p.fst)",
          "1: this is a part of a value with one owner" },
        // What the fourth review found
        { "let dup (n: i64) (x: 'a): ('a, 'a) = (x, x)\nlet f (t: own T) = ignore ((dup 1) t)",
          "2: this function can keep what it gets" },
        { "let dup (n: i64) (x: 'a): ('a, 'a) = (x, x)\nlet f (t: own T) =\n    let k = dup 1\n    ignore (k "
          "t)",
          "3: this function can keep what it gets" },
        { "type Taker = own T -> unit where 1 == 1\nlet twice (f: Taker) (t: own T): unit =\n    f t\n    f "
          "t",
          "4: 't' was handed over in line 5" },
        { "let pair (y: 'b): ('b, 'b) = (y, y)\nlet both (x: own 'a): ('a, 'a) = pair x",
          "2: the function can keep this value" },
        { "own type Box<'a> = { value: 'a }\nlet split (b: own Box<'a>): ('a, 'a) =\n"
          "    let { value = v } = b\n    (v, v)",
          "4: 'v' was handed over in line 6" },
        // What the first runs found
        { "let f (t: own T) =\n    t |> take\n    look t", "3: 't' was handed over in line 4" },
        { "let f (t: own T) =\n    t |> (take)\n    look t", "3: 't' was handed over in line 4" },
        { "let f (t: T) = t |> take", "1: 't' is only lent to this function" },
        { "let f (ts: list<T>) = fold 0 (fun sum t -> sum + look t) ts",
          "1: the function can keep this value" },
        // What the fifth review found
        { "let dup (x: 'a): ('a, 'a) = (x, x)\nlet get (): 'a -> ('a, 'a) = dup\n"
          "let f (t: own T) = ignore ((get ()) t)",
          "3: nobody sees what the function that this gives does" },
        { "let id (x: 'a): 'a = x\nlet get (): 'a -> 'a = id\nlet f (ts: own list<T>) = map (get ()) ts",
          "3: nobody sees what the function that this gives does" },
        // What nobody would close
        { "let f () = (makeC 1).c", "1: nobody closes this value" },
        { "let f (o: own option<C>) = ()", "1: this holds a value that has to be closed" },
        { "let f (o: option<C>) =\n    match Some (makeC 1) with\n    | Some _ -> ()\n    | None -> ()",
          "3: a value that has to be closed gets lost here" },
        { "let f () =\n    match Some (makeC 1) with\n    | _ -> ()",
          "3: a value that has to be closed gets lost" },
        { "let f () =\n    match makeC 1 with\n    | c as d -> ignore (lookC c)",
          "3: a value with one owner can have only one name" },
        { "let drop (x: own 'a): unit = ()\nlet f () = drop (makeC 1)", "2: a function that knows nothing" },
        { "let f () =\n    for c in [makeC 1] do\n        ignore (lookC c)", "2: a loop cannot close" },
        { "let f () =\n    let manual c = makeC 1\n    ()",
          "2: this value is closed at the end of its name" },
        { "let f (c: own C) (o: option<i64>) = Some (c, o?)",
          "1: if this leaves the function, nobody closes" },
        // What a reader of the checker found: the same value with another type,
        { "type Pos = T where self.n > 0\nlet f (t: own T) = Pos t",
          "2: a value with one owner cannot be converted" },
        { "type Pos = T where self.n > 0\nlet f (t: T) = tryPos t",
          "2: a value with one owner cannot be converted" },
        { "type Pos = T where self.n > 0\nlet f (t: own T) = t |> Pos",
          "2: a value with one owner cannot be converted" },
        { "type Pos = T where self.n > 0\nlet f (ts: list<T>) = map Pos ts",
          "2: a value with one owner cannot be converted" },
        // conditions,
        { "let f (t: own T) =\n    take t\n    assert look t == 1", "3: 't' was handed over in line 4" },
        { "let eat (t: own T): bool = true\nlet f (t: own T) =\n    assert eat t\n    look t",
          "3: a condition only looks at values" },
        { "let inc (t: mut T): bool = true\nlet f (t: mut T) =\n    assert inc (mut t)",
          "3: a condition only looks at values" },
        { "let f () =\n    assert lookC (makeC 1) == 1", "2: nobody closes this value" },
        { "let f (t: own T): unit\n    ensures look t == 1\n  = take t", "2: 't' was handed over in line 5" },
        { "let f (t: mut T): unit\n    ensures look (old t) == 1\n  = change (mut t)",
          "2: 'old' does not copy" },
        { "let f (t: own T) =\n    take t\n    while true do\n        invariant look t == 1\n        ()",
          "4: 't' was handed over in line 4" },
        { "let f () =\n    let t = make 1\n    let g (n: i64): i64\n        requires look t == n\n      = "
          "n\n    g",
          "6: this uses 't', and can still be there" },
        { "let f () =\n    let t = make 1\n    let g (n: (i64 where self > t.n)): i64 = n\n    take t\n    g "
          "3",
          "5: this function uses 't.n', which was handed over in line 6" },
        { "let f () =\n    let t = make 1\n    let mut n: (i64 where self > t.n) = 5\n    take t\n    n <- 0",
          "3: the condition of a type cannot use a value with one owner" },
        // rounds that end while a value is on its way,
        { "let f () =\n    for i in [1..3] do\n        let c = makeC i\n        match (Some c, (if i < 3 "
          "then\n"
          "            continue\n            0\n          else 0)) with\n        | (Some x, _) -> ignore "
          "(lookC x)\n"
          "        | (None, _) -> ()",
          "5: if this leaves the round, nobody closes" },
        // errors that get lost,
        { "let bad (): result<i64, C> = Error (makeC 1)\nlet f () = bad () ?| 3",
          "2: the 'Error' of this can hold" },
        // and functions that close, and can fail before they do.
        { "own type W closed by W.close = { c: C; m: i64 }\nmodule W =\n    let close (w: own W): unit =\n"
          "        println (1 / w.m)\n        let { c = _c; m = _ } = w\n        ()",
          "3: nobody would close the values" },
        // Functions that outlive what they use
        { "let f (t: own T) = fun () -> look t", "1: this uses 't', and can still be there" },
        { "let f (t: T) = fun () -> look t", "1: this uses 't', and can still be there" },
        { "let f (t: own T) = lazy (look t)", "1: this uses 't', and can still be there" },
        { "let f (t: own T) = seq { yield look t }", "1: this uses 't', and can still be there" },
        { "let f () =\n    let t = make 1\n    let g () = look t\n    g",
          "4: this uses 't', and can still be there" },
        { "let f (t: own T) = Some (fun () -> look t)", "1: this uses 't', and can still be there" },
        { "let id x = x\nlet f (t: own T) = id (fun () -> look t)",
          "2: this uses 't', and can still be there" },
        { "let f () =\n    let t = make 1\n    let g () = look t\n    take t\n    g ()",
          "5: this function uses 't', which was handed over in line 6" },
        // Functions that use what the call lends
        { "let mut t = make 1\nlet f (u: mut T) = t <- make 2\nf (mut t)", "3: nothing else can use 't'" },
        { "let mut t = make 1\nlet rec f (n: i64): unit = if n > 0 then g (mut t) n\n"
          "and g (u: mut T) (n: i64): unit = f (n - 1)",
          "2: nothing else can use 't'" },
    }));
    CAPTURE(source);
    auto const text = mistakesIn(source);
    CAPTURE(text);
    CHECK(std::format("\n{}", text).contains(std::format("\n{}", message)));
    CHECK_FALSE(text.contains("not inferred"));
}

TEST_CASE("Lending: what the library does with values that it is lent")
{
    enum class Does : uint8_t
    {
        Looks,  ///< It only looks at them.
        Keeps,  ///< It can keep them, so it is refused.
        NoCall, ///< There is no such call: it is for numbers or for what has an order, or its name has
                ///< another meaning here.
    };

    /// A call with `ts`, a list of values that are only lent.
    struct Row
    {
        std::string_view name;
        std::string_view call;
        Does does;
    };
    using enum Does;
    // Another rule refuses both functions for threads, since those get copies.
    constexpr auto Rows = std::to_array<Row>({
        { .name = "Buffer.ofList", .call = "Buffer.ofList ts", .does = Keeps },
        { .name = "Thread.each", .call = "Thread.each (fun t -> ignore (look t)) ts", .does = Looks },
        { .name = "Thread.map", .call = "Thread.map (fun t -> look t) ts", .does = Keeps },
        { .name = "append", .call = "append ts ts", .does = Keeps },
        { .name = "checkedSum", .call = "", .does = NoCall },
        { .name = "distinct", .call = "distinct ts", .does = Keeps },
        { .name = "drop", .call = "drop 1 ts", .does = Keeps },
        { .name = "each", .call = "each (fun t -> ignore (look t)) ts", .does = Looks },
        { .name = "exists", .call = "exists (fun t -> look t > 0) ts", .does = Looks },
        { .name = "filter", .call = "filter (fun t -> look t > 0) ts", .does = Keeps },
        { .name = "find", .call = "find (fun t -> look t > 0) ts", .does = Keeps },
        { .name = "flatten", .call = "flatten [ts]", .does = Keeps },
        { .name = "fold", .call = "fold 0 (fun sum t -> sum + look t) ts", .does = Keeps },
        { .name = "forall", .call = "forall (fun t -> look t > 0) ts", .does = Looks },
        { .name = "groupBy", .call = "groupBy look ts", .does = Keeps },
        { .name = "head", .call = "head ts", .does = Keeps },
        { .name = "isEmpty", .call = "isEmpty ts", .does = Looks },
        { .name = "last", .call = "last ts", .does = Keeps },
        { .name = "length", .call = "length ts", .does = Looks },
        { .name = "map", .call = "map look ts", .does = Looks },
        { .name = "nth", .call = "nth 1 ts", .does = Keeps },
        { .name = "reduce", .call = "reduce (fun a b -> a) ts", .does = Keeps },
        { .name = "reverse", .call = "reverse ts", .does = Keeps },
        { .name = "sort", .call = "", .does = NoCall },
        { .name = "sortBy", .call = "sortBy look ts", .does = Keeps },
        { .name = "sum", .call = "", .does = NoCall },
        { .name = "tail", .call = "tail ts", .does = Keeps },
        { .name = "take", .call = "", .does = NoCall },
        { .name = "turned", .call = "", .does = NoCall },
        { .name = "zip", .call = "zip ts [1]", .does = Keeps },
    });
    for (auto const& row: Rows)
    {
        if (row.does == NoCall)
            continue;
        CAPTURE(row.call);
        auto const text = mistakesIn(std::format("let f (ts: list<T>) = ignore ({})", row.call));
        CAPTURE(text);
        CHECK(text.empty() == (row.does == Looks));
        CHECK_FALSE(text.contains("not inferred"));
    }
    // Each function that gets a list of any type stands above.
    for (auto const& function: builtInLibrary().catalogue.functions())
    {
        auto const type = toString(function.type);
        auto const result = type.rfind("-> ");
        if (type.substr(0, result).contains("list<'"))
        {
            CAPTURE(function.name, type);
            CHECK(std::ranges::contains(Rows, function.name, &Row::name));
        }
    }
}

TEST_CASE("Lending: the time grows with the size of the function")
{
    // Each loop is looked at until nothing changes, also one in another one.
    auto source = std::string { "let f (t: own T) (b: bool) =\n" };
    for (auto const level: std::views::iota(1, 40))
        source += std::string(static_cast<std::size_t>(level) * 4, ' ') + "while b do\n";
    source += std::string(160, ' ') + "ignore (look t)\n";
    auto const start = std::chrono::steady_clock::now();
    CHECK(mistakesIn(source).empty());
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds { 20 });
}
