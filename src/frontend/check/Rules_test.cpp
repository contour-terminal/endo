// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <iterator>
#include <memory>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <frontend/check/Exhaustiveness.hpp>
#include <frontend/check/ProcessorTime_testing.hpp>
#include <frontend/check/Rules.hpp>
#include <frontend/check/TestInference.hpp>
#include <frontend/syntax/TestHint.hpp>

using namespace endo::frontend;
using namespace endo::frontend::testing;
using Catch::Generators::from_range;
using endo::typedtree::FileKind;

namespace
{

/// @return Everything that all checks report for a source, and which code in the hints does not parse.
[[nodiscard]] std::string checked(std::string_view source,
                                  FileKind kind = FileKind::Script,
                                  ModuleExports const& imported = {})
{
    auto names = resolvedWith(source, imported, kind);
    auto diagnostics = Diagnostics { "t.endo" };
    auto const file = infer(std::move(names.file), Catalogue::builtIn(), imported, diagnostics);
    checkExhaustiveness(file, Catalogue::builtIn(), imported, diagnostics);
    checkRules(file, Catalogue::builtIn(), imported, diagnostics);
    auto all = std::move(names.diagnostics);
    std::ranges::copy(diagnostics.all(), std::back_inserter(all));
    auto text = messages(all);
    for (auto const& diagnostic: all)
        for (auto const& code: syntax::testing::codeIn(diagnostic.hint))
            if (auto const mistake = code == "(…)" ? std::string {} : syntax::testing::mistakeInCode(code);
                !mistake.empty())
                text += std::format("the hint does not parse: {}", mistake);
    return text;
}

/// A program that breaks a rule, and one close to it that is correct.
struct Sample
{
    std::string_view wrong;
    std::string_view message; ///< A part of the only message.
    std::string_view right;
    FileKind kind = FileKind::Script;
};

constexpr auto Samples = std::to_array<Sample>({
    // Types whose values can reach themselves
    { .wrong = "type Node = { name: str; next: ref<option<Node>> }",
      .message = "1:6 a 'Node' can reach itself through 'next', so counting alone would never free it -> "
                 "write 'gc type Node', or refer to others by a number or a name",
      .right = "gc type Node = { name: str; next: ref<option<Node>> }" },
    // What other threads get, use and give is copied.
    { .wrong = "let f (g: i64 -> i64) = [1] |> Thread.map g",
      .message = "1:43 'Thread.map' needs a function that is written here, or a name of one that is defined "
                 "at the top level -> write fun x -> … here",
      .right = "let g (x: i64) = x\nlet f () = [1] |> Thread.map g" },
    { .wrong = "let f () = Thread.map",
      .message = "1:12 'Thread.map' has to get all of its arguments here -> write a function around it, such "
                 "as fun xs -> …",
      .right = "let f (xs: list<i64>) = Thread.map (fun x -> x + 1) xs" },
    { .wrong = "let f () = [1] |> Thread.map (fun x -> fun y -> x + y)",
      .message = "1:19 'Thread.map' copies what its threads get and give, but this has a function -> only "
                 "data can be copied: take out what the threads need before",
      .right = "let f () = [1] |> Thread.map (fun x -> (x, Some \"a\"))" },
    { .wrong = "let f (r: ref<i64>) = [r] |> Thread.map (fun x -> 1)",
      .message = "1:30 'Thread.map' copies what its threads get and give, but this has a ref -> only data "
                 "can be copied: take out what the threads need before",
      .right = "let f (r: ref<i64>) = [r.value] |> Thread.map (fun x -> 1)" },
    { .wrong = "let f (xs: list<'a>) = xs |> Thread.map (fun x -> 1)",
      .message = "1:30 'Thread.map' copies what its threads get and give, but this has a value of any type "
                 "-> only data can be copied: take out what the threads need before",
      .right = "let f (xs: list<str>) = xs |> Thread.map (fun x -> 1)" },
    { .wrong = "type T = { f: i64 -> i64 }\nlet f (t: T) = [1] |> Thread.map (fun x -> t.f x)",
      .message = "2:44 'Thread.map' copies 't' to its threads, but that has a function -> only data can be "
                 "copied: take out what the threads need before",
      .right = "type T = { n: i64 }\nlet f (t: T) = [1] |> Thread.map (fun x -> t.n + x)" },
    { .wrong = "let later = lazy 1\nlet g x = x + force later\nlet h x = g x\nlet r = [1] |> Thread.map h",
      .message = "4:27 'Thread.map' copies 'later' to its threads, but that has a 'lazy' -> only data can be "
                 "copied: take out what the threads need before",
      .right = "let now = 1\nlet g x = x + now\nlet h x = g x\nlet r = [1] |> Thread.map h" },
    { .wrong = "let f (h: FileHandle) = Thread.both (fun () -> File.readLine h) (fun () -> 1)",
      .message = "1:62 'Thread.both' copies 'h' to its threads, but that has a 'FileHandle' -> only data can "
                 "be copied: take out what the threads need before",
      .right = "let f (h: str) = Thread.both (fun () -> h) (fun () -> 1)" },
    // Whatever holds a value with one owner has one owner, too.
    { .wrong = "module J =\n    let close (j: own J): unit = ()\ntype J closed by J.close = { n: i64 }",
      .message =
          "only a value with one owner can be closed at the end of its name -> write: own type J closed by …",
      .right = "module J =\n    let close (j: own J): unit = ()\nown type J closed by J.close = { n: i64 }" },
    { .wrong = "own type T = { n: i64 }\ntype P = { t: T }",
      .message = "'t' of 'P' has one owner, so a 'P' has one, too -> write 'own type P'",
      .right = "own type T = { n: i64 }\nown type P = { t: T }" },
    { .wrong = "own type T = { n: i64 }\ntype P = | A of list<T> | B",
      .message = "a part of 'P' has one owner, so a 'P' has one, too",
      .right = "own type T = { n: i64 }\nown type P = | A of list<T> | B" },
    { .wrong = "own type T = { n: i64 }\ngc type N = { t: T; next: ref<option<N>> }",
      .message = "'t' of 'N' has one owner, but nobody knows when a value of a 'gc' type ends",
      .right = "own type T = { n: i64 }\ngc type N = { t: i64; next: ref<option<N>> }" },
    { .wrong = "own type T = { n: i64 }\nlet f () = ref (Some { n = 1 })",
      .message = "a 'ref' can be shared, so it cannot hold a value with one owner",
      .right = "own type T = { n: i64 }\nlet f () = Some { n = 1 }" },
    { .wrong = "gc type Tree = { label: ref<str>; children: list<Tree> }",
      .message = "1:1 a 'Tree' cannot reach itself through a ref, so it needs no 'gc' -> write: type Tree = ",
      .right = "type Tree = { label: ref<str>; children: list<Tree> }" },
    { .wrong = "type Cell<'a> = { content: ref<option<'a>> }\ntype Loop = { self: Cell<Loop> }",
      .message = "2:6 a 'Loop' can reach itself through 'self'",
      .right = "type Cell<'a> = { content: ref<option<'a>> }\ngc type Loop = { self: Cell<Loop> }" },
    { .wrong = "type L = { r: ref<option<lazy<L>>> }",
      .message = "1:6 a 'L' can reach itself through 'r'",
      .right = "type S = { next: unit -> S; n: ref<i64> }" },
    { .wrong = "type Slot<'a> = (ref<option<'a>>) where true\ntype Node = { next: Slot<Node> }",
      .message = "2:6 a 'Node' can reach itself through 'next'",
      .right = "type Pair<'a> = { one: ref<'a>; two: Pair<'a> }" },
    { .wrong = "type Next = (ref<option<Item>>) where true\ntype Item = { next: Next }",
      .message = "2:6 a 'Item' can reach itself through 'next'",
      .right = "type Next = (ref<option<Item>>) where true\ngc type Item = { next: Next }" },
    { .wrong = "gc type Next = (ref<option<Item>>) where true\ngc type Item = { next: Next }",
      .message = "1:1 'Next' stands for another type, so it cannot be marked with 'gc' -> mark the records "
                 "and unions that it is made of",
      .right = "gc type A = { c: ref<list<B>> }\ngc type B = { a: A }" },
    { .wrong = "type Cell<'a> = { content: ref<option<'a>> }\ntype Wrap<'a> = { inner: Cell<'a> }\ntype Loop "
               "= { self: Wrap<Loop> }",
      .message = "3:6 a 'Loop' can reach itself through 'self'",
      .right = "type Cell<'a> = { content: ref<option<'a>> }\ntype Wrap<'a> = { inner: Cell<'a> }" },
    { .wrong = "type Chain<'a> = { item: 'a; rest: option<Chain<ref<'a>>> }\ntype K = { c: Chain<K> }",
      .message = "2:6 a 'K' can reach itself through 'c'",
      .right = "type Chain<'a> = { item: 'a; rest: option<Chain<ref<'a>>> }" },
    { .wrong = "type P = { both: (i64, ref<list<P>>) }",
      .message = "1:6 a 'P' can reach itself through 'both'",
      .right = "gc type P = { both: (i64, ref<list<P>>) }" },
    { .wrong = "type DList<'a> = { v: 'a; prev: ref<option<DList<'a>>> }",
      .message = "1:6 a 'DList' can reach itself through 'prev'",
      .right = "gc type DList<'a> = { v: 'a; prev: ref<option<DList<'a>>> }" },
    { .wrong = "module M =\n    type N = { n: ref<option<N>> }",
      .message = "2:10 a 'N' can reach itself through 'n'",
      .right = "module M =\n    gc type N = { n: ref<option<N>> }" },
    // Constants that are not a number
    { .wrong = "println (0.0 / 0.0)",
      .message = "1:10 this is not a number -> test the operands first, as in: if b == 0.0 then",
      .right = "println (1.0 / 0.0, 1e308 * 10.0)" },
    { .wrong = "println (1.0 + (0.0 / -0.0))",
      .message = "1:17 this is not a number",
      .right = "println (1.0 + (0.0 / -1.0))" },
    { .wrong = "println (1.0 / 0.0 - 1.0 / 0.0)",
      .message = "1:10 this is not a number",
      .right = "println (1.0 / 0.0 + 1.0 / 0.0)" },
    { .wrong = "println (0.0 * (1.0 / 0.0))",
      .message = "1:10 this is not a number",
      .right = "println (2.0 * (1.0 / 0.0))" },
    { .wrong = "println (5.0 % 0.0)",
      .message = "1:10 this is not a number",
      .right = "println (5.0 % 2.0)" },
    { .wrong = "println ((-1.0) ** 0.5)",
      .message = "1:10 this is not a number",
      .right = "println ((-1.0) ** 2.0)" },
    { .wrong = "let x: f32 = 0.0 / 0.0\nprintln x",
      .message = "1:14 this is not a number",
      .right = "let x: f32 = 1.0 / 3.0\nprintln x" },
    { .wrong = "println (-(0.0 / 0.0))",
      .message = "1:12 this is not a number",
      .right = "let zero = 0.0\nprintln (zero / zero)" },
    // Names that a later version needs
    { .wrong = "type own = { x: i64 }",
      .message = "1:6 'own' is reserved for a later version of the language -> choose another name",
      .right = "let own = 1\nprintln own" },
    { .wrong = "type ieee64 = | A",
      .message = "1:6 'ieee64' is reserved for a later version of the language -> choose another name",
      .right =
          "type R = { ieee64: i64; unsafe: bool }\nlet r = { ieee64 = 1; unsafe = true }\nprintln r.ieee64" },
    { .wrong = "type lent = i64 where self >= 0",
      .message = "1:6 'lent' is reserved for a later version of the language -> choose another name",
      .right = "let lent (x: i64) = x" },
    { .wrong = "type crosses = { x: i64 }",
      .message = "1:6 'crosses' is reserved for a later version of the language -> choose another name",
      .right = "let crosses = 1\nprintln crosses" },
    { .wrong = "let tryF64 (x: i64) = Some x",
      .message = "1:5 'tryF64' is reserved for a later version of the language -> choose another name",
      .right = "let tryFloat (x: i64) = Some x" },
    { .wrong = "let unsafe = 1",
      .message = "1:5 'unsafe' is reserved for a later version of the language -> choose another name",
      .right = "let safe = 1\nprintln safe" },
    { .wrong = "let extern (x: i64) = x",
      .message = "1:5 'extern' is reserved for a later version of the language -> choose another name",
      .right = "let gc (x: i64) = x" },
    { .wrong = "let f (ieee32: i64) = ieee32",
      .message = "1:8 'ieee32' is reserved for a later version of the language -> choose another name",
      .right = "let f (gc: i64) = gc" },
    { .wrong = "match Some 1 with\n| Some unsafe -> println unsafe\n| None -> ()",
      .message = "2:8 'unsafe' is reserved for a later version of the language -> choose another name",
      .right = "match Some 1 with\n| Some safe -> println safe\n| None -> ()" },
    { .wrong = "match Some 1 with\n| Some 1 as extern -> println extern\n| _ -> ()",
      .message = "2:13 'extern' is reserved for a later version of the language -> choose another name",
      .right = "match Some 1 with\n| Some 1 as one -> println one\n| _ -> ()" },
    { .wrong = "println ((fun tryIeee64 -> 1) 2)",
      .message = "1:15 'tryIeee64' is reserved for a later version of the language -> choose another name",
      .right = "println ((fun x -> 1) 2)" },
    { .wrong = "module M =\n    let tryF32 (x: i64) = x",
      .message = "2:9 'tryF32' is reserved for a later version of the language -> choose another name",
      .right = "module M =\n    let half (x: i64) = x" },
    { .wrong = "module M =\n    type own = { x: i64 }",
      .message = "2:10 'own' is reserved for a later version of the language -> choose another name",
      .right = "module M =\n    type Own = { x: i64 }" },
    { .wrong = "let f () =\n    let mut unsafe = 1\n    unsafe <- 2\n    unsafe",
      .message = "2:13 'unsafe' is reserved for a later version of the language -> choose another name",
      .right = "let f () =\n    let mut n = 1\n    n <- 2\n    n" },
    // Values that nobody uses
    { .wrong = "let f (x: i64): result<i64, str> = Ok x\nf 1\nprintln 2",
      .message = "2:1 this result is not used -> ",
      .right = "let f (x: i64): result<i64, str> = Ok x\nignore (f 1)\nprintln 2" },
    { .wrong = "let f (x: i64) = x\nlet g () =\n    f 1\n    println 2",
      .message = "3:5 this value is not used -> ",
      .right = "let f (x: i64) = x\nlet g () =\n    println 2\n    f 1" },
    { .wrong = "42", .message = "1:1 this value is not used", .right = "println 42" },
    { .wrong = "let f ...(xs: list<str>) = println xs\nf",
      .message = "2:1 this function is not called",
      .right = "let f ...(xs: list<str>) = println xs\nf ()" },
    { .wrong = "let x = 1\nif x > 0 then 1 else 2",
      .message = "2:1 this value is not used",
      .right = "let x = 1\nif x > 0 then println 1 else println 2" },
    { .wrong = "let f () =\n    (& ls)\n    1",
      .message = "2:5 this result is not used",
      .right = "let f () =\n    & ls\n    Ok 1" },
    { .wrong = "(& ls)", .message = "1:1 this result is not used", .right = "& ls" },
    { .wrong = "module M =\n    let f x =\n        x + 1\n        x + 2",
      .message = "3:9 this value is not used",
      .right = "module M =\n    let f x =\n        x + 2" },
    { .wrong = "module M =\n    1\n    let f x = x + 1",
      .message = "2:5 a module contains only definitions",
      .right = "module M =\n    let one = 1\n    let f x = x + 1" },
    { .wrong = "let f xs = xs |> map (_ + 1)\nlet g () = { f [1]; 2 }",
      .message = "this value is not used",
      .right = "let f xs = xs |> map (_ + 1)\nlet g () = { ignore (f [1]); 2 }" },
    // `let mut` in functions
    { .wrong =
          "let f (xs: list<f64>) =\n    let mut k = 2.0\n    k <- k + 1.0\n    map (fun x -> x * k + k) xs",
      .message = "4:23 a function inside of its block cannot use the variable 'k' -> use a 'ref'",
      .right = "let f (xs: list<f64>) =\n    let mut k = 2.0\n    k <- k + 1.0\n    let last = k\n"
               "    map (fun x -> x * last) xs" },
    { .wrong = "let f () =\n    let mut k = 2\n    let add x = x + k\n    add 1",
      .message = "use a 'ref'",
      .right = "let f () =\n    let k = ref 2\n    let add x = x + k.value\n    add 1" },
    { .wrong = "let f () =\n    let mut k = 2\n    let set x = k <- x\n    set 1",
      .message = "use a 'ref'",
      .right = "let f () =\n    let set x =\n        let mut k = 2\n        k <- x\n    set 1" },
    { .wrong = "let f (xs: list<i64>) =\n    let mut k = 2\n    map (_ + k) xs",
      .message = "use a 'ref'",
      .right = "let mut k = 2\nlet f (xs: list<i64>) =\n    map (_ + k) xs" },
    { .wrong = "let f () =\n    let mut k = 2\n    lazy (k + 1)",
      .message = "use a 'ref'",
      .right = "let f () =\n    let mut k = 2\n    lazy (let mut k = 3 in k + 1)" },
    { .wrong = "let f () =\n    let mut k = 2\n    seq { yield k }",
      .message = "use a 'ref'",
      .right = "let f () =\n    let mut k = 2\n    let j = k\n    seq { yield j }" },
    // Types that contain themselves in the argument of a function
    { .wrong = "type Knot = | Knot of (Knot -> i64)",
      .message = "1:24 the type 'Knot' refers to itself in a function's argument",
      .right = "type Knot = | Knot of (i64 -> Knot)" },
    { .wrong = "type A = | A of (B -> i64)\ntype B = | B of A | None1",
      .message = "1:18 the type 'A' refers to itself in a function's argument",
      .right = "type A = | A of (B -> i64)\ntype B = | B of i64" },
    { .wrong = "type Box<'a> = | Box of ('a -> i64)\ntype Knot = | Knot of Box<Knot>",
      .message = "2:27 the type 'Knot' refers to itself in a function's argument",
      .right = "type Box<'a> = | Box of 'a\ntype Knot = | Knot of Box<Knot> | End" },
    { .wrong = "type Box<'a> = | Box of ('a -> i64)\ntype Bag<'b> = { box: Box<list<'b>> }\n"
               "type Knot = | Knot of Bag<Knot>",
      .message = "3:27 the type 'Knot' refers to itself",
      .right = "type Box<'a> = | Box of ('a -> i64)\ntype Bag<'b> = { box: Box<list<'b>> }\n"
               "type Knot = | Knot of Bag<i64>" },
    { .wrong = "type R = { f: (i64, list<R>) -> i64 }",
      .message = "the type 'R' refers to itself",
      .right = "type R = { f: (i64, list<i64>) -> option<R> }" },
    { .wrong = "type K = | K of ((K -> i64) -> i64)",
      .message = "the type 'K' refers to itself",
      .right = "type K = | K of ((i64 -> i64) -> K)" },
    { .wrong = "module M =\n    type K = | K of (K -> i64)",
      .message = "the type 'K' refers to itself",
      .right = "type K = | K of i64\nmodule M =\n    type L = | L of (K -> i64)" },
    // Values that must be closed
    { .wrong = "let f () =\n    let fd = (File.open \"a\" \"r\")?\n    Ok 1",
      .message = "2:9 this value must be closed -> write 'let use'",
      .right = "let f () =\n    let use fd = (File.open \"a\" \"r\")?\n    Ok 1" },
    { .wrong = "let f () =\n    let mut fd = (File.open \"a\" \"r\")?\n    Ok 1",
      .message = "must be closed",
      .right = "let f () =\n    let manual fd = (File.open \"a\" \"r\")?\n    File.close fd\n    Ok 1" },
    { .wrong = "let f () =\n    let _ = (File.open \"a\" \"r\")?\n    Ok 1",
      .message = "must be closed",
      .right = "let f () =\n    match File.open \"a\" \"r\" with\n    | Ok fd -> 1\n    | Error _ -> 2" },
    { .wrong = "let f () =\n    let (fd, n) = ((File.open \"a\" \"r\")?, 1)\n    Ok n",
      .message = "2:10 this value must be closed",
      .right = "let f () =\n    match File.open \"a\" \"r\" with\n    | Ok fd -> 1\n    | Error _ -> 2" },
    // exit
    { .wrong = "let f () =\n    println 1\n    exit 1\nf ()",
      .message = "3:5 'exit' is only allowed at the top level of a script -> ",
      .right = "let f () = println 1\nf ()\nexit 1" },
    { .wrong = "each (fun x -> exit x) [1]",
      .message = "only allowed at the top level of a script",
      .right = "for x in [1] do\n    if x > 1 then exit x" },
    { .wrong = "let quit = exit\nquit 1",
      .message = "1:12 'exit' cannot be used as a value -> write it with its code: 'exit 1'",
      .right = "let quit = 1\nquit |> exit" },
    { .wrong = "exit 1",
      .message = "'exit' cannot be used in a file that the shell runs",
      .right = "println 1",
      .kind = FileKind::Session },
    { .wrong = "let x: i64 = exit 1",
      .message = "only allowed at the top level of a script",
      .right = "let x: i64 = 1",
      .kind = FileKind::Module },
    { .wrong = "let x: lazy<i64> = lazy (exit 1)",
      .message = "only allowed at the top level of a script",
      .right = "let x: i64 = exit 1" },
    // Commands that were meant as an alias
    { .wrong = "let ls = & ls -la",
      .message = "1:5 this runs 'ls' once, and 'ls' is then how that ended -> for an alias, write "
                 "let ls ...args = & ls ...args",
      .right = "let ls ...args = & ls -la ...args",
      .kind = FileKind::Session },
    { .wrong = "let make = & make",
      .message = "1:5 this runs 'make' once",
      .right = "let built = & make",
      .kind = FileKind::Session },
    { .wrong = "let git = & git status",
      .message = "1:5 this runs 'git' once",
      .right = "let date = (& date)?",
      .kind = FileKind::Session },
    // Functions of modules
    { .wrong = "let half x = x / 2.0",
      .message = "1:5 spell out the types of the exported function 'half' -> write let half (x: f64): f64",
      .right = "let half (x: f64): f64 = x / 2.0",
      .kind = FileKind::Module },
    { .wrong = "let half (x: f64) = x / 2.0",
      .message = "spell out the types",
      .right = "let private half x = x / 2.0",
      .kind = FileKind::Module },
    { .wrong = "let half x: f64 = x / 2.0",
      .message = "spell out the types",
      .right = "let limit = 2.0",
      .kind = FileKind::Module },
    { .wrong = "let half = fun x -> x / 2.0",
      .message = "spell out the types of the exported function 'half' -> write let half: f64 -> f64",
      .right = "let half: f64 -> f64 = fun x -> x / 2.0",
      .kind = FileKind::Module },
    { .wrong = "let add (x: i64) (y: i64): i64 = x + y\nlet next = add 1",
      .message = "2:5 spell out the types of the exported function 'next' -> write let next: i64 -> i64",
      .right = "let add (x: i64) (y: i64): i64 = x + y\nlet three = add 1 2",
      .kind = FileKind::Module },
    { .wrong = "let now () = 1",
      .message = "write let now (): i64",
      .right = "let now (): i64 = 1",
      .kind = FileKind::Module },
    { .wrong = "let first (a, b) = a + b + 1",
      .message = "spell out the types of the exported function 'first' -> its type is (i64, i64) -> i64",
      .right = "let first ((a, b): (i64, i64)): i64 = a + b + 1",
      .kind = FileKind::Module },
    { .wrong = "module Inner =\n    let id x = x",
      .message = "2:9 spell out the types of the exported function 'id' -> write let id (x: 'a): 'a",
      .right = "module Inner =\n    let id (x: 'a): 'a = x",
      .kind = FileKind::Module },
    { .wrong = "let Zero with\n    get () = 0",
      .message = "spell out the types of the exported function 'get' -> write get (): i64",
      .right = "let Zero with\n    get (): i64 = 0",
      .kind = FileKind::Module },
    // yield
    { .wrong = "let s: seq<i64> = seq { each (fun x -> yield x) [1] }",
      .message = "not inside a lambda",
      .right = "let s: seq<i64> = seq { for x in [1] do yield x }" },
    { .wrong = "let rec f () =\n    seq {\n        let use fd = open1 ()\n        yield 1\n    }\n"
               "and open1 (): FileHandle = unreachable",
      .message = "4:9 'yield' cannot stand in a block with 'let use' -> ",
      .right = "let rec f () =\n    let use fd = open1 ()\n    seq {\n        yield 1\n    }\n"
               "and open1 (): FileHandle = unreachable" },
    { .wrong = "let s (p: str) =\n    seq {\n        match File.open p \"r\" with\n"
               "        | Ok fd -> yield 1\n        | Error _ -> yield 2\n    }",
      .message = "4:20 'yield' cannot stand in an arm that closes a value",
      .right = "let s (r: result<FileHandle, str>) =\n    seq {\n        match r with\n"
               "        | Ok fd -> yield 1\n        | Error _ -> yield 2\n    }" }, // The caller has it.
    // break and continue
    { .wrong = "for x in [1] do\n    try println x finally break",
      .message = "2:27 'break' cannot leave a 'finally' -> ",
      .right = "for x in [1] do\n    try println x finally println 2\n    break" },
    { .wrong = "for x in [1] do\n    try println x finally\n        if x > 1 then continue",
      .message = "'continue' cannot leave a 'finally'",
      .right = "for x in [1] do\n    try println x finally\n        for y in [2] do continue" },
    { .wrong = "for x in [1] do\n    let s = seq { yield x; break }\n    each println (Seq.toList s)",
      .message = "'break' cannot leave a 'seq'",
      .right = "let s = seq { for x in [1] do { yield x; break } }" },
    { .wrong = "for x in [1] do\n    let l = lazy (if x > 1 then break)\n    force l",
      .message = "'break' cannot leave a 'lazy'",
      .right = "let l = lazy { for x in [1] do break }\nforce l" },
    { .wrong = "for x in [1] do\n    each (fun y -> if y > 1 then break) [x]",
      .message = "'break' cannot leave a function",
      .right = "each (fun y -> for z in [y] do break) [1]" },
    { .wrong = "println 1\nbreak", .message = "2:1 'break' stands outside of a loop", .right = "println 1" },
    // Commands in conditions
    { .wrong = "let f (a: i64): i64\n    requires (& ls).isOk\n  = a",
      .message = "2:15 a command cannot run in a condition -> run it in a function",
      .right = "let f (a: i64): i64\n    requires a > 0\n  = a + (if (& ls).isOk then 1 else 2)" },
    { .wrong = "let f (a: i64 where (& ls).isOk): i64 = a",
      .message = "a command cannot run in a condition",
      .right = "let f (a: i64 where self > 0): i64 = a" },
    { .wrong = "type T = i64 where (& ls).isOk",
      .message = "a command cannot run in a condition",
      .right = "type T = i64 where self > 0" },
    { .wrong = "assert (& ls).isOk",
      .message = "a command cannot run in a condition",
      .right = "if (& ls).isOk then println 1" },
    { .wrong = "assume (& ls).isOk because \"a\"",
      .message = "a command cannot run in a condition",
      .right = "assume 1 > 0 because \"a\"" },
    { .wrong = "let mut n = 3\nwhile n > 0 do\n    decreases (match (& ls) with | Ok _ -> 1 | Error _ -> n)\n"
               "    n <- n - 1",
      .message = "a command cannot run in a condition",
      .right = "let mut n = 3\nwhile n > 0 && (& ls).isOk do\n    decreases n\n    n <- n - 1" },
    // `exit` behind a dot
    { .wrong = "let f (code: i64): i64 = code.exit",
      .message = "1:26 'exit' is only allowed at the top level of a script",
      .right = "let code = 1\ncode.exit" },
    { .wrong = "let f (code: i64): i64 = code.exit",
      .message = "only allowed at the top level of a script",
      .right = "let f (code: i64): i64 = code",
      .kind = FileKind::Module },
    { .wrong = "let x = 1\nx.exit",
      .message = "2:1 'exit' cannot be used in a file that the shell runs",
      .right = "let x = 1",
      .kind = FileKind::Session },
    { .wrong = "[1] |> each (_.exit)",
      .message = "only allowed at the top level of a script",
      .right = "[1] |> each (fun x -> println x)" },
    { .wrong = "let s: seq<i64> = seq { yield (exit 1) }",
      .message = "only allowed at the top level of a script",
      .right = "let s: seq<i64> = seq { yield 1 }" },
    { .wrong = "let P with\n    get (): i64 = exit 1",
      .message = "only allowed at the top level of a script",
      .right = "let P with\n    get (): i64 = 1" },
    { .wrong = "let f () = println $\"{exit 1}\"",
      .message = "1:23 ",
      .right = "let f () = println $\"{1}\"" },
    // The condition of an element is one, though the program has written none.
    { .wrong =
          "let f () =\n    let mut k = 2\n    let xs: list<(i64 where self > k)> = [3]\n    k <- 4\n    xs",
      .message =
          "3:36 the condition of an element cannot use the variable 'k' -> keep its value in a 'let' in "
          "front of it, and use that",
      .right = "let f () =\n    let mut k = 2\n    let least = k\n"
               "    let xs: list<(i64 where self > least)> = [3]\n    k <- 4\n    xs" },
    // Comprehensions
    { .wrong = "let f ys =\n    let mut n = 0\n    [for y in ys -> force (lazy (y + n))]",
      .message = "3:38 a function inside of its block cannot use the variable 'n' -> use a 'ref'",
      .right = "let f ys =\n    let mut n = 0\n    [for y in ys when y > n -> { n <- n + 1; y + n }]" },
    { .wrong = "let f xs =\n    let mut n = [1]\n    map (fun x -> [for y in n -> x + y]) xs",
      .message = "a function inside of its block cannot use the variable 'n'",
      .right = "let f ys =\n    let mut n = [1]\n    n <- [2]\n    [for y in ys -> for z in n -> y + z]" },
    { .wrong = "for x in [1] do println [for y in [x] -> { if y > 1 then break; y }]",
      .message = "'break' cannot leave a comprehension -> use a 'for' loop in place of it",
      .right = "for x in [1] do println [for y in [x] -> { for z in [y] do break; y }]" },
    { .wrong = "println [for y in [1] -> { if y > 1 then break; y }]",
      .message = "'break' stands outside of a loop",
      .right = "println [for y in [1] -> y]" },
    { .wrong = "let f (): list<i64> = [for x in [1] -> exit x]",
      .message = "'exit' is only allowed at the top level of a script",
      .right = "let xs: list<i64> = [for x in [1] -> exit x]" },
    { .wrong = "let f (g: i64 -> result<i64, str>) = [for x in [1] -> { g x; 1 }]",
      .message = "this result is not used",
      .right = "let f (g: i64 -> result<i64, str>) = Ok [for x in [1] -> (g x)?]" },
    { .wrong = "let s = seq { println [for x in [1] -> { yield x; 1 }] }",
      .message = "'yield' must be a line of its own in a 'seq'",
      .right = "let s = seq { for x in [1] do yield x }" },
    { .wrong = "let f (x: i64): result<i64, str> = Ok x\nlet _ = map f [1]",
      .message = "2:5 this result is not used",
      .right = "let f (x: i64): result<i64, str> = Ok x\nlet _ = map (fun x -> f) [1]" },
    { .wrong = "let f (x: i64): result<i64, str> = Ok x\nlet _ = (f 1, 2)",
      .message = "2:5 this result is not used",
      .right = "let f (x: i64): result<i64, str> = Ok x\nignore (f 1, 2)" },
    { .wrong = "let f (x: i64): result<i64, str> = Ok x\nlet (n, _) = (1, Some (f 1))\nprintln n",
      .message = "2:9 this result is not used",
      .right = "let (n, _) = (1, Some 1)\nprintln n" },
    { .wrong = "type P = { left: result<i64, str>; right: i64 }\nlet mk (x: i64): P = { left = Ok x; right = "
               "x }\nlet { right; _ } = mk 1\nprintln right",
      .message = "3:5 '_' drops the field 'left', which holds a result -> handle its 'Error'",
      .right = "type P = { left: i64; right: i64 }\nlet mk (x: i64): P = { left = x; right = x }\nlet { "
               "right; _ } = mk 1\nprintln right" },
    { .wrong = "type P = { left: result<i64, str>; right: i64 }\nlet mk (x: i64): P = { left = Ok x; right = "
               "x }\nlet ({ right; _ }, n) = (mk 1, 2)\nprintln (right + n)",
      .message = "3:6 '_' drops the field 'left'",
      .right = "type P = { left: result<i64, str>; right: i64 }\nlet mk (x: i64): P = { left = Ok x; right = "
               "x }\nlet { left; _ } = mk 1\nprintln left.isOk" },
    { .wrong = "type Q<'a> = { item: 'a; n: i64 }\nlet mk (x: i64): Q<result<i64, str>> = { item = Ok x; n = "
               "x }\nlet { n; _ } = mk 1\nprintln n",
      .message = "'_' drops the field 'item'",
      .right = "type Q<'a> = { item: 'a; n: i64 }\nlet mk (x: i64): Q<i64> = { item = x; n = x }\nlet { n; _ "
               "} = mk 1\nprintln n" },
    // A name for the whole keeps its parts.
    { .wrong =
          "let pair (x: i64): (result<i64, str>, i64) = (Ok x, x)\nlet ((r, n) as p) = pair 1\nprintln n",
      .message = "2:7 'r' holds a result",
      .right = "let pair (x: i64): (result<i64, str>, i64) = (Ok x, x)\nlet ((r, n) as p) = pair 1\nprintln "
               "(fst p).isOk" },
    { .wrong = "let pair (x: i64): (result<i64, str>, i64) = (Ok x, x)\nlet g () =\n    let ((_, n) as p) = "
               "pair 1\n    n",
      .message = "3:11 this result is not used",
      .right = "let pair (x: i64): (result<i64, str>, i64) = (Ok x, x)\nlet g () =\n    let ((_, n) as p) = "
               "pair 1\n    p" },
    { .wrong = "let pair (x: i64): (result<i64, str>, i64) = (Ok x, x)\nlet (((r, m) as q, n) as p) = (pair "
               "1, 2)\nprintln n",
      .message = "'r' holds a result",
      .right = "let pair (x: i64): (result<i64, str>, i64) = (Ok x, x)\nlet (((r, m) as q, n) as p) = (pair "
               "1, 2)\nprintln (fst q).isOk" },
    { .wrong = "let pair (x: i64): (result<i64, str>, i64) = (Ok x, x)\nlet ((r, n) as p) = pair 1",
      .message = "'r' holds a result",
      .right = "let pair (x: i64): (result<i64, str>, i64) = (Ok x, x)\nlet ((r, n) as p) = pair 1\nprintln "
               "r.isOk" },
    { .wrong = "let pair (x: i64): (result<i64, str>, i64) = (Ok x, x)\nlet private ((r, n) as p) = pair 1",
      .message = "'r' holds a result",
      .right = "let pair (x: i64): (result<i64, str>, i64) = (Ok x, x)\nlet ((_, n) as p) = pair 1",
      .kind = FileKind::Module },
    // To take apart what has a name, or a part of it, loses nothing if something else looks at the rest.
    { .wrong = "let f (n: i64): result<i64, str> = Ok n\nlet pair = (1, f 0)\nlet (a, _) = pair\nprintln a",
      .message = "2:5 'pair' holds a result that is never looked at",
      .right = "let f (n: i64): result<i64, str> = Ok n\nlet pair = (1, f 0)\nlet (a, _) = pair\nprintln "
               "a\nignore pair" },
    { .wrong = "type J = { id: i64; outcome: result<i64, str> }\nlet job = { id = 1; outcome = Ok 0 }\nlet "
               "{ id; _ } = job\nprintln id",
      .message = "2:5 'job' holds a result that is never looked at",
      .right = "type J = { id: i64; outcome: result<i64, str> }\nlet job = { id = 1; outcome = Ok 0 }\nlet "
               "{ id; _ } = job\nprintln (id, job.outcome)" },
    { .wrong = "let f (n: i64): result<i64, str> = Ok n\nlet g () =\n    let p = (f 1, f 2)\n    let (a, _) "
               "= p\n    let (b, _) = p\n    (a, b)",
      .message = "3:9 'p' holds a result that is never looked at",
      .right = "let f (n: i64): result<i64, str> = Ok n\nlet g () =\n    let p = (f 1, f 2)\n    let (a, _) "
               "= p\n    let (_, b) = p\n    (a, b)" },
    // A part can be taken apart too.
    { .wrong = "let f (n: i64): result<i64, str> = Ok n\nlet g () =\n    let p = ((f 1, 2), 3)\n    let (q, "
               "_) = p\n    let (_, n) = q\n    n",
      .message = "3:9 'p' holds a result that is never looked at",
      .right = "let f (n: i64): result<i64, str> = Ok n\nlet g () =\n    let p = ((f 1, 2), 3)\n    let (q, "
               "_) = p\n    let (r, _) = q\n    r" },
    // The arms of a `match` lose what none of them looks at.
    { .wrong = "let f (n: i64): result<i64, str> = Ok n\nprintln (match (1, f 0) with | (a, _) -> a)",
      .message = "2:36 this result is not used",
      .right = "let f (n: i64): result<i64, str> = Ok n\nprintln (match (1, f 0) with | (0, _) -> 0 | (a, Ok "
               "b) -> a + b | _ -> 1)" },
    { .wrong = "let f (n: i64): result<i64, str> = Ok n\nprintln (match f 8 with | _ -> 2)",
      .message = "2:27 this result is not used",
      .right = "let f (n: i64): result<i64, str> = Ok n\nprintln (match f 8 with | Ok _ -> 1 | _ -> 2)" },
    { .wrong = "let f (n: i64): result<i64, str> = Ok n\nprintln (match f 8 with | r -> 2)",
      .message = "2:27 'r' holds a result that is never looked at",
      .right = "let f (n: i64): result<i64, str> = Ok n\nprintln (match f 8 with | r when r.isOk -> 1 | _ -> "
               "2)" },
    { .wrong =
          "let f (n: i64): result<i64, str> = Ok n\nlet g (x: i64) =\n    match (f 1, x) with\n    | (_, "
          "0) | (_, 1) -> 1\n    | _ -> 2",
      .message = "4:8 this result is not used",
      .right =
          "let f (n: i64): result<i64, str> = Ok n\nlet g (x: i64) =\n    match (f 1, f x) with\n    | _ "
          "when x > 5 -> 0\n    | (_, Ok n) -> n\n    | (Ok n, _) -> n\n    | _ -> 2" },
    { .wrong =
          "let f (n: i64): result<i64, str> = Ok n\nlet g () =\n    let p = (f 1, 2)\n    match p with\n  "
          "  | (_, n) -> n",
      .message = "3:9 'p' holds a result that is never looked at",
      .right =
          "let f (n: i64): result<i64, str> = Ok n\nlet g () =\n    let p = (f 1, 2)\n    match p with\n  "
          "  | (Ok m, n) -> m + n\n    | (_, n) -> n" },
    { .wrong =
          "let f (n: i64): result<i64, str> = Ok n\nlet g () =\n    let r = f 1\n    match r with | _ -> 1",
      .message = "3:9 'r' holds a result that is never looked at",
      .right = "let f (n: i64): result<i64, str> = Ok n\nlet g (r: result<i64, str>) =\n    match map f [1] "
               "with\n    | first :: _ -> first\n    | _ -> r" },
    { .wrong =
          "let f (n: i64): result<i64, str> = Ok n\nlet g (x: i64) =\n    match (f 1, x) with\n    | (r, "
          "0) | (r, 1) -> 1\n    | _ -> 2",
      .message = "4:8 'r' holds a result that is never looked at",
      .right =
          "let f (n: i64): result<i64, str> = Ok n\nlet g (x: i64) =\n    match (f 1, x) with\n    | (r, "
          "0) | (r, 1) -> r\n    | _ -> Ok 2" },
    // A name in the value of a `match` keeps its result.
    { .wrong =
          "let f (n: i64): result<i64, str> = Ok n\nlet g (o: option<i64>) =\n    match (o, f 1) with\n    "
          "| (Some a, _) -> a\n    | (None, _) -> 0",
      .message = "4:16 this result is not used",
      .right =
          "let g (o: option<i64>) (r: result<i64, str>): i64 =\n    match (o, r) with\n    | (Some a, _) "
          "-> a\n    | (None, _) -> r ?| 0" },
    { .wrong =
          "let f (n: i64): result<i64, str> = Ok n\nlet g (o: option<i64>) =\n    let r = f 1\n    match "
          "(o, r) with\n    | (Some a, _) -> a\n    | (None, _) -> 0",
      .message = "3:9 'r' holds a result that is never looked at",
      .right =
          "let f (n: i64): result<i64, str> = Ok n\nlet g (o: option<i64>) =\n    let r = f 1\n    match "
          "(o, r) with\n    | (Some a, _) -> a\n    | (None, _) -> r ?| 0" },
    { .wrong = "let f (n: i64): result<i64, str> = Ok n\nlet g () =\n    let r = f 1\n    let s = f 2\n    "
               "match ((r, 1), s) with\n    | ((Ok n, _), _) -> n\n    | _ -> 0",
      .message = "4:9 's' holds a result that is never looked at",
      .right = "let f (n: i64): result<i64, str> = Ok n\nlet g () =\n    let r = f 1\n    let s = f 2\n    "
               "match ((r, 1), s) with\n    | ((Ok n, _), _) -> n\n    | (_, Ok n) -> n\n    | _ -> 0" },
    // To read a part of what is built in the same place
    { .wrong = "let f (n: i64): result<i64, str> = Ok n\nprintln (f 7, 1).1",
      .message = "2:10 this result is not used",
      .right = "let f (n: i64): result<i64, str> = Ok n\nprintln (f 7, 1).0" },
    { .wrong = "let f (n: i64): result<i64, str> = Ok n\nprintln ({ id = 1; outcome = f 7 }).id\ntype J = { "
               "id: i64; outcome: result<i64, str> }",
      .message = "2:30 this result is not used",
      .right = "let f (n: i64): result<i64, str> = Ok n\nprintln ({ id = 1; outcome = f 7 }).outcome\ntype J "
               "= { id: i64; outcome: result<i64, str> }" },
    { .wrong = "type S = { count: i64; last: result<i64, str> }\ntype O = { inner: S; n: i64 }\nlet mk (x: "
               "i64): S = { count = x; last = Ok x }\nlet f (s: S) =\n    let { count; _ } = mk 1\n    count",
      .message = "5:9 '_' drops the field 'last'",
      .right =
          "type S = { count: i64; last: result<i64, str> }\ntype O = { inner: S; n: i64 }\nlet mk (x: i64): "
          "S = { count = x; last = Ok x }\nlet f (s: S) =\n    let { count; _ } = s\n    (count, s.last)" },
    { .wrong = "let pair (x: i64): (result<i64, str>, i64) = (Ok x, x)\nlet f () =\n    let (_, n) = pair "
               "1\n    n",
      .message = "3:10 this result is not used",
      .right = "let pair (x: i64): (result<i64, str>, i64) = (Ok x, x)\nlet f () =\n    let p = pair 1\n    "
               "let (_, n) = p\n    (n, fst p)" },
    { .wrong = "type S = { count: i64; last: result<i64, str> }\ntype O = { inner: S; n: i64 }\nlet mk (x: "
               "i64): S = { count = x; last = Ok x }\nlet f (o: O) =\n    let _ = o.inner\n    1",
      .message = "5:9 this result is not used",
      .right =
          "type S = { count: i64; last: result<i64, str> }\ntype O = { inner: S; n: i64 }\nlet mk (x: i64): "
          "S = { count = x; last = Ok x }\nlet f (o: O) =\n    let { count; _ } = (o.inner)\n    count" },
    { .wrong =
          "let pair (x: i64): (result<i64, str>, i64) = (Ok x, x)\nlet f () =\n    let _ = pair 1\n    1",
      .message = "3:9 this result is not used",
      .right = "let pair (x: i64): (result<i64, str>, i64) = (Ok x, x)\nlet f (all: list<(result<i64, str>, "
               "i64)>) =\n    let c = ref (pair 1)\n    let (_, n) = c.value\n    n" },
    { .wrong = "let f (r: result<i64, str>) =\n    let _ = r\n    1",
      .message = "2:9 this result is not used",
      .right = "let pair (x: i64): (result<i64, str>, i64) = (Ok x, x)\nlet f (p: (result<i64, str>, i64)) "
               "=\n    let ((r, n) as q) = p\n    n" },
    { .wrong = "let f (r: result<i64, str>) =\n    let (_ as x) = r\n    1",
      .message = "2:10 this result is not used",
      .right = "let pair (x: i64): (result<i64, str>, i64) = (Ok x, x)\nlet p = pair 1\nlet (_, n) = "
               "p\nprintln (n, (fst p).isOk)" },
    // What a `lazy` or `ref` with a name hands out is still in it.
    { .wrong = "let pair (x: i64): (result<i64, str>, i64) = (Ok x, x)\nlet f () =\n    let (_, n) = force "
               "(lazy (pair 1))\n    n",
      .message = "3:10 this result is not used",
      .right = "let pair (x: i64): (result<i64, str>, i64) = (Ok x, x)\nlet f () =\n    let l = lazy (pair "
               "1)\n    let (_, n) = force l\n    n" },
    { .wrong = "let pair (x: i64): (result<i64, str>, i64) = (Ok x, x)\nlet f () =\n    let (_, n) = (ref "
               "(pair 1)).value\n    n",
      .message = "3:10 this result is not used",
      .right = "let pair (x: i64): (result<i64, str>, i64) = (Ok x, x)\nlet f (p: (result<i64, str>, i64)) "
               "=\n    let (_, n) = (ref p).value\n    n" },
    { .wrong = "let pair (x: i64): (result<i64, str>, i64) = (Ok x, x)\nlet f (l: lazy<(result<i64, str>, "
               "i64)>) =\n    let _ = force l\n    1",
      .message = "3:9 this result is not used",
      .right = "let pair (x: i64): (result<i64, str>, i64) = (Ok x, x)\nlet f (l: lazy<(result<i64, str>, "
               "i64)>) =\n    let (_, n) = l |> force\n    n" },
    // A property gives a new value each time.
    { .wrong = "let P with\n    get (): (result<i64, str>, i64) = (Ok 1, 2)\nlet (_, n) = P\nprintln n",
      .message = "3:6 this result is not used",
      .right = "let P with\n    get (): (option<i64>, i64) = (Some 1, 2)\nlet (_, n) = P\nprintln n" },
    { .wrong = "module M =\n    let P with\n        get (): (result<i64, str>, i64) = (Ok 1, 2)\nlet (_, n) "
               "= M.P\nprintln n",
      .message = "4:6 this result is not used",
      .right = "module M =\n    let p: (result<i64, str>, i64) = (Ok 1, 2)\nlet (_, n) = M.p\nprintln (n, "
               "fst M.p)" },
    { .wrong = "module M =\n    let p: (result<i64, str>, i64) = (Ok 1, 2)\nlet (_, n) = M.p\nprintln n",
      .message = "2:9 'p' holds a result that is never looked at",
      .right = "module M =\n    let p: (result<i64, str>, i64) = (Ok 1, 2)\nlet (_, n) = M.p\nlet r = "
               "M.p.0\nprintln (n, r)" },
    // A type that is made of ever larger ones
    { .wrong = "type T<'a> =\n    | Leaf\n    | Node of 'a * T<('a, 'a)>\nlet f (t: T<FileHandle>) =\n    "
               "let u = t\n    1",
      .message = "5:9 this value holds one that must be closed",
      .right = "type T<'a> =\n    | Leaf\n    | Node of 'a * T<('a, 'a)>\nlet f (t: T<i64>) =\n    let u = "
               "t\n    1" },
    { .wrong = "type T<'a> =\n    | Leaf\n    | Node of 'a * T<('a, 'a)>\nlet f (t: T<result<i64, str>>) =\n "
               "   let u = t\n    1",
      .message = "5:9 'u' holds a result",
      .right =
          "type T<'a> =\n    | Leaf\n    | Node of T<('a, 'a)>\nlet f (t: T<i64>) =\n    let u = t\n    1" },
    // Hints that work at the top level of a module
    { .wrong = "let private open1 (): FileHandle = unreachable\nlet private fd = open1 ()",
      .message = "2:13 this value must be closed -> open it in a function",
      .right = "let private open1 (): FileHandle = unreachable\nlet private g () =\n    let use fd = open1 "
               "()\n    1",
      .kind = FileKind::Module },
    { .wrong =
          "let private open1 (): FileHandle = unreachable\nmodule M =\n    let private fd = (open1 (), 1)",
      .message = "3:17 this value holds one that must be closed -> open it in a function",
      .right = "let one = 1",
      .kind = FileKind::Module },
    { .wrong = "let private open1 (): FileHandle = unreachable\nlet one = (let fd = open1 () in 1)",
      .message = "this value must be closed -> write 'let use'",
      .right = "let private open1 (): FileHandle = unreachable\nlet one = (let use fd = open1 () in 1)",
      .kind = FileKind::Module },
    // Values that a module would keep open
    { .wrong = "let private open1 (): FileHandle = unreachable\nlet use fd = open1 ()",
      .message = "2:9 'let use' cannot stand at the top level of a module -> open it in a function",
      .right = "let private open1 (): FileHandle = unreachable\nlet private f () =\n    let use fd = open1 "
               "()\n    1",
      .kind = FileKind::Module },
    { .wrong = "let private open1 (): FileHandle = unreachable\nmodule Inner =\n    let use fd = open1 ()",
      .message = "3:13 'let use' cannot stand at the top level of a module",
      .right = "let private open1 (): FileHandle = unreachable\n"
               "let one = (let use fd = open1 () in 1)",
      .kind = FileKind::Module },
    { .wrong = "let open1 (): FileHandle = unreachable\nlet fd = open1 ()",
      .message = "this value must be closed",
      .right = "let open1 (): FileHandle = unreachable\nlet use fd = open1 ()" },
    // Results that are lost through a `let`
    { .wrong = "let f (x: i64): result<i64, str> = Ok x\nlet _ = f 1",
      .message = "2:5 this result is not used -> handle its 'Error' with 'match' or '?', or write ignore (…)",
      .right = "let f (x: i64): result<i64, str> = Ok x\nignore (f 1)" },
    { .wrong = "let _ = & make", .message = "1:5 this result is not used", .right = "& make" },
    { .wrong = "let f (x: i64): result<i64, str> = Ok x\nlet (_, n) = (f 1, 2)\nprintln n",
      .message = "2:6 this result is not used",
      .right = "let f (x: i64): option<i64> = Some x\nlet (_, n) = (f 1, 2)\nprintln n" },
    { .wrong = "let x = & make",
      .message = "1:5 'x' holds a result that is never looked at -> handle its 'Error' with 'match' or '?', "
                 "or write ignore (…)",
      .right = "let x = & make\nprintln x.isOk" },
    { .wrong = "let f () =\n    let _made = & make\n    1",
      .message = "2:9 '_made' holds a result that is never looked at",
      .right = "let f () =\n    let made = & make\n    fun () -> made" },
    { .wrong = "let f (x: i64): result<i64, str> = Ok x\nlet g () =\n    let all = map f [1]\n    1",
      .message = "3:9 'all' holds a result that is never looked at",
      .right =
          "let f (x: i64): result<i64, str> = Ok x\nlet g () =\n    let all = map (fun x -> f) [1]\n    1" },
    { .wrong = "let f (x: i64): result<i64, str> = Ok x\nlet g () =\n    let mut last = f 1\n    last <- f 2",
      .message = "3:13 'last' holds a result that is never looked at",
      .right = "let f (x: i64): result<i64, str> = Ok x\nlet g () =\n    let mut last = f 1\n    last <- f "
               "2\n    last" },
    { .wrong = "type R = { r: result<i64, str> }\nlet x = { r = Ok 1 }",
      .message = "2:5 'x' holds a result that is never looked at",
      .right = "type R = { r: i64 -> result<i64, str> }\nlet x = { r = fun y -> Ok y }" },
    { .wrong = "module M =\n    let x: result<i64, str> = Ok 1",
      .message = "'x' holds a result",
      .right = "module M =\n    let x: result<i64, str> = Ok 1\nprintln M.x.isOk" },
    { .wrong = "let private x: result<i64, str> = Ok 1",
      .message = "'x' holds a result",
      .right = "let x: result<i64, str> = Ok 1",
      .kind = FileKind::Module },
    { .wrong = "let private x: result<i64, str> = Ok 1",
      .message = "'x' holds a result",
      .right = "let x: result<i64, str> = Ok 1",
      .kind = FileKind::Session },
    // Two functions number their names in the same way.
    { .wrong = "let f (x: i64) =\n    let r: result<i64, str> = Ok x\n    x\nlet g (y: i64) =\n"
               "    let s: result<i64, str> = Ok y\n    s",
      .message = "2:9 'r' holds a result",
      .right = "let f () =\n    let mut n = 1\n    n <- 2\n    n\nlet g () =\n    let k = 1\n    map (fun x "
               "-> x + k) [1]" },
    // Open files inside of other values
    { .wrong = "let f () =\n    let all = ((File.open \"a\" \"r\")?, 1)\n    Ok 1",
      .message = "2:9 this value holds one that must be closed -> take it apart with 'match': an arm closes "
                 "what it names",
      .right = "let f () =\n    let use fd = (File.open \"a\" \"r\")?\n    Ok 1" },
    { .wrong = "let f () =\n    let all = [(File.open \"a\" \"r\")?]\n    Ok 1",
      .message = "holds one that must be closed",
      .right = "let f () =\n    let all = [fun () -> File.open \"a\" \"r\"]\n    Ok 1" },
    { .wrong = "let f () =\n    let opened = File.open \"a\" \"r\"\n    opened.isOk",
      .message = "2:9 this value holds one that must be closed",
      .right =
          "let f () =\n    match File.open \"a\" \"r\" with\n    | Ok fd -> true\n    | Error _ -> false" },
    { .wrong = "type C<'a> = { inner: 'a }\ntype L =\n    | L of C<FileHandle>\n    | More of L\n"
               "let f (fd: FileHandle) =\n    let l = L { inner = fd }\n    1",
      .message = "6:9 this value holds one that must be closed",
      .right = "type C<'a> = { inner: 'a }\ntype L =\n    | L of C<(FileHandle -> i64)>\n    | More of L\n"
               "let f (fd: FileHandle) =\n    let l = L { inner = fun x -> 1 }\n    1" },
    { .wrong = "let f (fd: FileHandle) =\n    let r = ref fd\n    1",
      .message = "2:13 a 'ref' cannot hold a value that must be closed",
      .right = "let f (fd: FileHandle) =\n    let r = ref 1\n    1" },
    { .wrong = "let f (fd: FileHandle) =\n    let r = Some fd |> ref\n    1",
      .message = "a 'ref' cannot hold a value that must be closed",
      .right = "let f (fd: FileHandle) =\n    let r = Some 1 |> ref\n    1" },
    { .wrong = "let f () = File.open \"a\" \"r\"\nlet fd = f ()",
      .message = "2:5 this value holds one that must be closed",
      .right = "type FileHandle = { a: i64 }\nlet fd = { a = 1 }" },
    // What a block gives after it closed it
    { .wrong = "let f () =\n    let use file = (File.open \"a\" \"r\")?\n    Ok file",
      .message =
          "3:8 'file' is closed at the end of this block -> write 'let manual', and close it in the caller",
      .right = "let f () =\n    let manual file = (File.open \"a\" \"r\")?\n    Ok file" },
    { .wrong = "let f (g: FileHandle) =\n    let use file = g\n    file",
      .message = "'file' is closed at the end of this block",
      .right = "let f (g: FileHandle) =\n    let use file = g\n    File.readLine file" },
    { .wrong = "let f () =\n    let use file = (File.open \"a\" \"r\")?\n    Ok (1, [file])",
      .message = "3:13 'file' is closed",
      .right = "let f () =\n    let use file = (File.open \"a\" \"r\")?\n    Ok (1, [File.readLine file])" },
    { .wrong = "type H = { h: FileHandle }\nlet f () =\n    let use file = (File.open \"a\" \"r\")?\n    Ok "
               "{ h = file }",
      .message = "4:14 'file' is closed",
      .right = "type H = { h: result<option<str>, str> }\nlet f () =\n    let use file = (File.open \"a\" "
               "\"r\")?\n    Ok { h = File.readLine file }" },
    { .wrong = "let f () =\n    let use file = (File.open \"a\" \"r\")?\n    file |> Ok",
      .message = "'file' is closed at the end of this block",
      .right = "let f () =\n    let use file = (File.open \"a\" \"r\")?\n    file |> File.readLine |> Ok" },
    { .wrong = "let f () =\n    let use file = (File.open \"a\" \"r\")?\n    (if 1 > 2 then Error \"x\" else "
               "Ok (file))",
      .message = "'file' is closed at the end of this block",
      .right = "let f () =\n    let use file = (File.open \"a\" \"r\")?\n    (if 1 > 2 then Error \"x\" else "
               "Ok (File.readLine file))" },
    { .wrong = "let f (o: option<FileHandle>) (g: FileHandle) =\n    let use file = g\n    match o with\n    "
               "| Some h -> h\n    | None ->\n        println 1\n        file",
      .message = "'file' is closed at the end of this block",
      .right = "let f (o: option<FileHandle>) (g: FileHandle) =\n    let use file = g\n    match o with\n    "
               "| Some h -> h\n    | None ->\n        println (File.readLine file).isOk\n        g" },
    { .wrong = "let f (g: FileHandle) =\n    let h = 1\n    println h\n    ignore (File.readLine (let use "
               "file = g in file))",
      .message = "'file' is closed at the end of this block",
      .right = "let f (g: FileHandle) =\n    ignore (let use file = g in File.readLine file)" },
    { .wrong = "let f (g: FileHandle) =\n    let use file = g\n    let n = 1\n    (let k = n in (file, k))",
      .message = "'file' is closed at the end of this block",
      .right = "let f (g: FileHandle) =\n    let use file = g\n    (let file = 1 in file)" },
    { .wrong = "let f (g: FileHandle) (o: option<FileHandle>) =\n    let use file = g\n    o ?| file",
      .message = "'file' is closed at the end of this block",
      .right = "let f (g: FileHandle) =\n    let use file = g\n    let read = fun (file: FileHandle) -> "
               "file\n    (File.readLine file, 1)" },
    { .wrong = "let f (g: FileHandle): result<i64, FileHandle> =\n    let use file = g\n    let n = (if 1 > "
               "2 then Ok 1 else Error file)?\n    Ok n",
      .message = "3:44 'file' is closed",
      .right = "let f (g: FileHandle): result<i64, str> =\n    let use file = g\n    let r = (try (if 1 > 2 "
               "then Ok 1 else Error file)? with | Error _ -> 1)\n    Ok r" },
    // What a block gives out runs only after it closed the file
    { .wrong = "let f (g: FileHandle) =\n    let use file = g\n    Ok (seq { yield (File.readLine file) })",
      .message = "3:36 'file' is closed at the end of this block, and this runs later -> read what is needed "
                 "into a list first, or write 'let manual' and give 'file' out too",
      .right =
          "let f (g: FileHandle) =\n    let use file = g\n    Ok [for i in 1..2 -> File.readLine file]" },
    { .wrong = "let f (g: FileHandle) =\n    let use file = g\n    fun () -> File.readLine file",
      .message = "'file' is closed at the end of this block, and this runs later",
      .right = "let f (g: FileHandle) =\n    let use file = g\n    (fun () -> File.readLine file) ()" },
    { .wrong = "let f (g: FileHandle) =\n    let use file = g\n    lazy (File.readLine file)",
      .message = "'file' is closed at the end of this block, and this runs later",
      .right = "let f (g: FileHandle) =\n    let use file = g\n    force (lazy (File.readLine file))" },
    { .wrong = "let f (g: FileHandle) =\n    let use file = g\n    fun () -> file",
      .message = "'file' is closed at the end of this block, and this runs later",
      .right = "let f (g: FileHandle) =\n    let manual file = g\n    (file, fun () -> File.readLine file)" },
    { .wrong = "type R = { read: i64; more: unit -> list<FileHandle> }\nlet f (g: FileHandle) =\n    let use "
               "file = g\n    Some { read = 1; more = fun () -> [file] }",
      .message = "'file' is closed at the end of this block, and this runs later",
      .right = "let f (path: str) =\n    seq { for i in 1..2 do yield (let use file = (File.open path \"r\") "
               "?| unreachable in File.readLine file) }" },
    { .wrong = "let f (g: FileHandle) =\n    let use file = g\n    let all = seq { yield (File.readLine "
               "file) }\n    Ok all",
      .message = "'file' is closed at the end of this block, and this runs later",
      .right =
          "let f (g: FileHandle) =\n    let use file = g\n    let all = [File.readLine file]\n    Ok all" },
    { .wrong = "let f (g: FileHandle) =\n    let use file = g\n    let read = fun () -> File.readLine file\n "
               "   Some (read, 1)",
      .message = "'file' is closed at the end of this block, and this runs later",
      .right = "let f (g: FileHandle) =\n    let use file = g\n    let read = fun () -> File.readLine file\n "
               "   Some (read (), 1)" },
    { .wrong = "let f (g: FileHandle) =\n    let use file = g\n    let read (n: i64) = (File.readLine file, "
               "n)\n    read",
      .message = "'file' is closed at the end of this block, and this runs later",
      .right = "let f (g: FileHandle) =\n    let use file = g\n    let read (n: i64) = (File.readLine file, "
               "n)\n    read 1" },
    // One mistake, one error
    { .wrong = "let rec f () =\n    seq {\n        let use fd = open1 ()\n        yield 1\n        yield 2\n"
               "        if true then yield 3\n    }\nand open1 (): FileHandle = unreachable",
      .message = "4:9 'yield' cannot stand in a block with 'let use'",
      .right = "let f () =\n    seq {\n        yield 1\n        yield 2\n    }" },
    { .wrong = "type Vec<'a, 'n: i64> = { items: list<'a> }\nlet f (v: Vec<i64, (1 + (& ls))>) = 1",
      .message = "a command cannot run in",
      .right = "type Vec<'a, 'n: i64> = { items: list<'a> }\nlet f (v: Vec<i64, (1 + 2)>) = 1" },
    // yield in try
    { .wrong = "let s = seq { try yield 1 finally println 2 }",
      .message = "not inside a lambda -> collect the elements in a list and yield them behind the 'try'",
      .right = "let s = seq { yield (try 1 finally println 2) }" },
    { .wrong = "let s = seq {\n    try { if true then yield 1 } with | _ -> println 2\n}",
      .message = "collect the elements in a list and yield them behind the 'try'",
      .right = "let s = seq { yield 1 }" },
    // yield below other parts
    { .wrong = "let s (fd: FileHandle) = seq { (let use f = fd in yield 1) }",
      .message = "'yield' cannot stand in a block with 'let use'",
      .right = "let s (fd: FileHandle) = seq { (let f = 1 in yield f) }" },
    { .wrong =
          "let s (fd: FileHandle) =\n    seq {\n        let use f = fd\n        if true then yield 1\n    }",
      .message = "4:22 'yield' cannot stand",
      .right = "let s () = seq { if true then yield 1 }" },
    { .wrong = "let s (fd: FileHandle) =\n    seq {\n        let use f = fd\n        if true then println 1 "
               "else yield 1\n    }",
      .message = "4:37 'yield' cannot stand",
      .right = "let s () = seq { if true then println 1 else yield 1 }" },
    { .wrong = "let s (fd: FileHandle) =\n    seq {\n        let use f = fd\n        for x in [1] do yield "
               "x\n    }",
      .message = "4:25 'yield' cannot stand",
      .right = "let s () = seq { for x in [1] do yield x }" },
    { .wrong =
          "let s (fd: FileHandle) =\n    seq {\n        let use f = fd\n        while true do yield 1\n    }",
      .message = "4:23 'yield' cannot stand",
      .right = "let s () = seq { while true do yield 1 }" },
    // Other places
    { .wrong = "1",
      .message = "1:1 this value is not used",
      .right = "println 1",
      .kind = FileKind::Session },
    { .wrong = "for x in [1] do\n    invariant (& ls).isOk\n    println x",
      .message = "a command cannot run in a condition",
      .right = "for x in [1] do\n    invariant x > 0\n    println x" },
    { .wrong = "let v = ref 0\nlet P with\n    get (): option<i64> = Some v.value\n    and set (Some x) = "
               "v.value <- x",
      .message = "this pattern does not fit every value, missing: None -> use 'match'",
      .right = "let v = ref 0\nlet P with\n    get (): i64 = v.value\n    and set (x) = v.value <- x" },
    { .wrong = "let f (r: result<result<i64, str>, result<i64, str>>) = try r with | Error (Error _) -> Ok 1",
      .message = "missing: Error (Ok _)",
      .right = "let f (r: result<result<i64, str>, result<i64, str>>) = try r with | Error _ -> Ok 1" },
    { .wrong = "let f (r: result<i64, str>) = try r with | (Ok v as w) -> v | Error _ -> 1",
      .message = "'try' has no arm for 'Ok'",
      .right = "let f (r: result<i64, str>) = try r with | (Error v as w) -> 1" },
    // Exports
    { .wrong = "let v = ref 0\nlet P with\n    get (): i64 = v.value\n    and set (x) = v.value <- x",
      .message = "spell out the types of the exported function 'set' -> write set (value: i64)",
      .right = "let v = ref 0\nlet P with\n    get (): i64 = v.value\n    and set (x: i64) = v.value <- x",
      .kind = FileKind::Module },
    { .wrong = "let P with\n    get () = 1",
      .message = "spell out the types of the exported function 'get'",
      .right = "let private P with\n    get () = 1",
      .kind = FileKind::Module },
    { .wrong = "let half = fun (x: f64) -> x / 2.0",
      .message = "spell out the types",
      .right = "let half = fun (x: f64): f64 -> x / 2.0",
      .kind = FileKind::Module },
    { .wrong = "let count ...rest: i64 = length (\"a\" :: rest)",
      .message = "spell out the types of the exported function 'count' -> its type is list<str> -> i64",
      .right = "let count ...(rest: list<str>): i64 = length (\"a\" :: rest)",
      .kind = FileKind::Module },
    { .wrong = "let (f, g) = (fun x -> x + 1, fun y -> y + 2)",
      .message = "1:6 spell out the types of the exported function 'f' -> write a 'let' of its own for it: "
                 "'let f: i64 -> i64'",
      .right = "let (a, b) = (1, 2)",
      .kind = FileKind::Module },
    // Types that refer to themselves
    { .wrong = "type K =\n    | A of (K -> i64)\n    | B of (K -> str)",
      .message = "2:13 the type 'K' refers to itself",
      .right = "type K =\n    | A of (i64 -> K)\n    | B of (str -> K)" },
    // Reported by other checks
    { .wrong = "let f (o: option<i64>) =\n    let (Some x) = o\n    x",
      .message = "use 'match'",
      .right = "let f (o: option<i64>) =\n    match o with\n    | Some x -> x\n    | None -> 0" },
    { .wrong = "let r = ref (fun x -> x + 1)",
      .message = "cannot hold a function",
      .right = "let r = ref 1" },
    { .wrong = "let mut r = fun x -> x + 1",
      .message = "cannot hold a function",
      .right = "let f () =\n    let mut r = fun x -> x + 1\n    r 1" },
    { .wrong = "type H = { run: i64 -> i64 }\nlet mut h = { run = fun x -> x + 1 }",
      .message = "cannot hold a function",
      .right = "type H = { run: i64 -> i64 }\nlet h = { run = fun x -> x + 1 }" },
    { .wrong = "let f x = x + 1\nlet g x = x + 2\nprintln (f == g)",
      .message = "cannot be compared",
      .right = "let f x = x + 1\nlet g x = x + 2\nprintln (f 1 == g 1)" },
    { .wrong = "println ([ref 1] == [ref 2])",
      .message = "cannot be compared",
      .right = "println ([1] == [2])" },
    { .wrong = "println (true < false)", .message = "cannot be compared", .right = "println (1 < 2)" },
    { .wrong = "type S = | C of radius: f64 | P\nlet f (s: S) = s.radius",
      .message = "not every case",
      .right = "type S = | C of radius: f64 | P of radius: f64\nlet f (s: S) = s.radius" },
});

} // namespace

TEST_CASE("Rules: a program that breaks a rule, and one that does not")
{
    auto const& sample = GENERATE(from_range(Samples));
    CAPTURE(sample.wrong, sample.right);
    auto const found = checked(sample.wrong, sample.kind);
    auto const foundInRight = checked(sample.right, sample.kind);
    CAPTURE(found, foundInRight);
    CHECK(found.contains(sample.message));
    CHECK(std::ranges::count(found, '\n') == 1);
    CHECK(foundInRight.empty());
}

TEST_CASE("Rules: each type of a circle through a ref needs the mark")
{
    auto const throughOf = [](std::string_view source) {
        auto const found = checked(source);
        CAPTURE(found);
        CHECK(std::ranges::count(found, '\n') == 2);
        return found;
    };
    auto const first = throughOf("type A = { b: B }\ntype B =\n    | Back of ref<list<A>>\n    | End");
    CHECK(first.contains("1:6 a 'A' can reach itself through 'b'"));
    CHECK(first.contains("2:6 a 'B' can reach itself through 'Back'"));
    auto const second =
        throughOf("type Cell<'a> = { content: ref<option<'a>> }\ntype A = { c: Cell<B> }\ntype B = { a: A }");
    CHECK(second.contains("2:6 a 'A' can reach itself through 'c'"));
    CHECK(second.contains("3:6 a 'B' can reach itself through 'a'"));
    auto const third = throughOf("type T =\n    | A of ref<option<U>>\n    | B of T\ntype U = { t: T }");
    CHECK(third.contains("1:6 a 'T' can reach itself through 'A'"));
    CHECK(third.contains("4:6 a 'U' can reach itself through 't'"));
}

TEST_CASE("Rules: a mark is not called needless if a name in the type is not known")
{
    auto const found = checked("gc type N = { next: ref<option<Nod>> }");
    CAPTURE(found);
    CHECK(std::ranges::count(found, '\n') == 1);
    CHECK_FALSE(found.contains("needs no 'gc'"));
}

TEST_CASE("Rules: types of other modules on a circle through a ref")
{
    auto imported = exportsOf({ { .name = "Tools",
                                  .source = "type Cell<'a> = { content: ref<option<'a>> }\n"
                                            "type Slot<'a> = (ref<option<'a>>) where true\n"
                                            "type Plain<'a> = { item: 'a }\n"
                                            "gc type Own = { next: ref<option<Own>> }\n" } });
    CHECK(imported.at("Tools")->types.at("Own").isCollected);
    CHECK_FALSE(imported.at("Tools")->types.at("Cell").isCollected);
    auto const with = [&](std::string_view type) {
        return checked(std::format("import Tools\n{}", type), FileKind::Script, imported);
    };
    CHECK(with("type Loop = { self: Tools.Cell<Loop> }")
              .contains("2:6 a 'Loop' can reach itself through 'self'"));
    CHECK(with("type Loop = { self: Tools.Slot<Loop> }")
              .contains("2:6 a 'Loop' can reach itself through 'self'"));
    CHECK(with("gc type Loop = { self: Tools.Cell<Loop> }").empty());
    CHECK(with("type Tree = { below: list<Tools.Plain<Tree>> }").empty());
    CHECK(with("type User = { own: Tools.Own }").empty());

    // Nothing is known about a type whose module has an error.
    auto broken = *imported.at("Tools");
    broken.types.at("Cell").parts.reset();
    imported.insert_or_assign("Tools", std::make_shared<ModuleInterface const>(std::move(broken)));
    CHECK(with("type Loop = { self: Tools.Cell<Loop> }")
          == "2:6 a 'Loop' may reach itself through 'self', since nothing is known about 'Tools.Cell' -> "
             "correct the module 'Tools' first\n");
    CHECK(with("gc type Loop = { self: Tools.Cell<Loop> }").empty());
    CHECK(with("type Tree = { below: list<Tree>; name: Tools.Cell<str> }").empty());
}

TEST_CASE("Rules: a division of whole numbers by zero is not about floats")
{
    CHECK_FALSE(checked("println (0 / 0)").contains("this is not a number"));
}

TEST_CASE("Rules: a reserved name is reported where it is declared, not where it is used")
{
    CHECK(std::ranges::count(checked("println (ieee64 1)"), '\n') == 1);
    CHECK_FALSE(checked("println (ieee64 1)").contains("reserved"));
    CHECK(checked("let extern\n    with get () = 1\nprintln 1").contains("1:5 'extern' is reserved"));
}

TEST_CASE("Rules: types of other modules in the argument of a function")
{
    auto const all = exportsOf({
        { .name = "Hidden",
          .source =
              "type Taker<'a> = { take: 'a -> i64 }\ntype Pair<'a, 'b> = { first: 'a; run: 'b -> i64 }\n" },
        { .name = "Lib",
          .source = "import Hidden\ntype Box<'a> = { item: 'a }\n"
                    "type Rose<'a> =\n    | Tip\n    | Fork of 'a * list<Rose<'a>>\n"
                    "type Sink<'a> = | Sink of Hidden.Taker<list<'a>>\n"
                    "type Swap<'a, 'b> = | Swap of Hidden.Pair<'b, 'a>\n"
                    "type Run<'a> = 'a -> i64\n"
                    "type Vec<'a, 'n: i64, 'b> = { items: list<'a>; f: 'b -> i64 }\n"
                    "module Inner =\n    type Sink<'a> = | Sink of ('a -> i64)\n" },
        { .name = "Other", .source = "type Box<'a> = { item: 'a -> i64 }\n" },
    });

    /// A type that is made of one of another module; whether it is an error.
    struct ModuleSample
    {
        std::string_view type; ///< In place of `{}` in `type K = | K of {} | End`.
        bool isWrong;
    };

    auto const sample = GENERATE(values<ModuleSample>({
        { "Lib.Box<K>", false },
        { "Lib.Rose<K>", false },
        { "Lib.Box<Lib.Rose<list<K>>>", false },
        { "Lib.Box<(K -> i64)>", true },
        { "Lib.Inner.Sink<K>", true },
        // Through the type of a module that is not imported here
        { "Lib.Sink<K>", true },
        { "Lib.Sink<i64>", false },
        { "Lib.Swap<K, i64>", true },
        { "Lib.Swap<i64, K>", false },
        // A name for a function type, and a parameter that stands for a value
        { "Lib.Run<K>", true },
        { "Lib.Vec<K, 3, i64>", false },
        { "Lib.Vec<i64, 3, K>", true },
        // The same name in two modules
        { "Other.Box<K>", true },
        { "Other.Box<Lib.Box<K>>", true },
        { "Lib.Box<Other.Box<i64>>", false },
    }));
    auto imported = all;
    imported.erase("Hidden");
    CAPTURE(sample.type);
    auto const found =
        checked(std::format("import Lib\nimport Other\ntype K = | K of {} | End\n", sample.type),
                FileKind::Script,
                imported);
    CAPTURE(found);
    CHECK(found.contains("the type 'K' refers to itself in a function's argument") == sample.isWrong);
    CHECK(std::ranges::count(found, '\n') == (sample.isWrong ? 1 : 0));
}

TEST_CASE("Rules: a value and a property of another module are taken apart")
{
    auto const imported = exportsOf({ { .name = "Lib",
                                        .source = "let pair: (result<i64, str>, i64) = (Ok 1, 2)\n"
                                                  "let Next with\n"
                                                  "    get (): (result<i64, str>, i64) = (Ok 1, 2)\n" } });
    CHECK(checked("import Lib\nlet (_, n) = Lib.pair\nprintln n", FileKind::Script, imported).empty());
    CHECK(checked("import Lib\nopen Lib\nlet (_, n) = pair\nprintln n", FileKind::Script, imported).empty());
    CHECK(checked("import Lib\nlet (_, n) = Lib.Next\nprintln n", FileKind::Script, imported)
              .contains("2:6 this result is not used"));
}

TEST_CASE("Rules: a 'match' whose arms cannot be read loses nothing")
{
    auto const found =
        checked("let f (n: i64): result<i64, str> = Ok n\nlet r = f 1\nmatch r with\nmatch f 2 with\n");
    CHECK(!found.empty());
    CHECK(!found.contains("result"));
}

TEST_CASE("Rules: an error of inference causes no others")
{
    constexpr auto Sources = std::to_array<std::string_view>({
        "let f () = println 1\nf\nprintln 2",
        "println 1 2 3",
        "let x: i64 = \"a\"\nx + \"b\"\nprintln 1",
        "let f () =\n    1 + \"a\"\n    println 1",
        "let half x = x / \"a\"",
        "let mut f = fun x -> x + 1\nlet g () = f 1",
        "yield 1",
    });
    for (auto const source: Sources)
    {
        CAPTURE(source);
        auto const kind = source.starts_with("let half") ? FileKind::Module : FileKind::Script;
        auto const found = checked(source, kind);
        CAPTURE(found);
        CHECK(!found.empty());
        auto names = resolved(source, {}, kind);
        auto diagnostics = Diagnostics { "t.endo" };
        auto const file = infer(std::move(names.file), Catalogue::builtIn(), {}, diagnostics);
        CHECK(static_cast<std::size_t>(std::ranges::count(found, '\n')) == diagnostics.all().size());
    }
}

TEST_CASE("Rules: errors stand in the order of their places")
{
    CHECK(checked("1\nlet f () = exit 1\n2")
          == "1:1 this value is not used -> keep it with 'let', or write 'ignore' in front of it\n"
             "2:12 'exit' is only allowed at the top level of a script -> "
             "return a result, and call 'exit' where it is used\n"
             "3:1 this value is not used -> keep it with 'let', or write 'ignore' in front of it\n");
}

TEST_CASE("Rules: the time grows with the size of the file")
{
    auto const seconds = [](int count) {
        auto source = std::string {};
        for (auto const index: std::views::iota(0, count))
            source +=
                std::format("type T{0} = | A{0} of (i64 -> i64) | B{0} of list<T{1}>\n"
                            "let f{0} (x: i64) =\n    let mut k = x\n    k <- k + 1\n    println k\n    k\n",
                            index,
                            std::max(index - 1, 0));
        auto const result = inferred(source);
        CHECK(messages(result.diagnostics).empty());
        return timeOf([&] {
            auto diagnostics = Diagnostics { "t.endo" };
            checkRules(result.file, Catalogue::builtIn(), {}, diagnostics);
            CHECK(diagnostics.all().empty());
        });
    };
    // A smaller file fits into the cache of the processor and is much faster. Linear would be 4 times as
    // long, quadratic 16 times.
    CHECK(isTrueOnce([&] { return seconds(9600) < seconds(2400) * 14; }));
}

TEST_CASE("Rules: a long chain and a dense net of types")
{
    constexpr auto Count = 3000;
    auto chain = std::string {};
    for (auto const index: std::views::iota(0, Count))
        chain += std::format("type T{} = | A{} of T{}\n", index, index, index + 1);
    CHECK(checked(chain + std::format("type T{} = | End of (T0 -> i64)", Count))
              .contains("the type 'T3000' refers to itself"));
    CHECK(checked(chain + std::format("type T{} = | End of T0 | Stop", Count)).empty());
}

TEST_CASE("Rules: many types that lead to each other through a ref")
{
    constexpr auto Count = 5000;
    auto row = std::string {};
    for (auto const index: std::views::iota(0, Count))
        row += std::format("type T{} = {{ next: ref<option<T{}>> }}\n", index, index + 1);
    CHECK(checked(row + std::format("type T{} = {{ last: i64 }}", Count)).empty());
    auto const circle = checked(row + std::format("type T{} = {{ first: T0 }}", Count));
    CHECK(std::ranges::count(circle, '\n') == Count + 1);

    constexpr auto Dense = 300;
    auto all = std::string {};
    for (auto const index: std::views::iota(0, Dense))
        all += std::format("{}T{}", index == 0 ? "" : ", ", index);
    auto net = std::string {};
    for (auto const index: std::views::iota(0, Dense))
        net += std::format("gc type T{} = {{ all: ref<list<({})>> }}\n", index, all);
    CHECK(checked(net).empty());
}
