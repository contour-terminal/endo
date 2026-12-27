// SPDX-License-Identifier: Apache-2.0
#include <core/platform/testing/InMemoryFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <chrono>
#include <expected>
#include <format>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <codegen/Builtins.hpp>
#include <codegen/CompiledModule.hpp>
#include <codegen/Compiler.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/Library.hpp>
#include <frontend/check/Lowering.hpp>
#include <frontend/check/Modules.hpp>
#include <frontend/check/TestFixes.hpp>
#include <runtime/Host.hpp>
#include <runtime/Session.hpp>
#include <typedtree/Tree.hpp>

using namespace endo;

namespace
{

/// Collects what programs print.
class TestHost final: public runtime::Host
{
  public:
    platform::WriteResult write(runtime::Stream /*stream*/, std::string_view text) noexcept override
    {
        output += text;
        return platform::WriteResult::Complete;
    }

    platform::WriteResult flush() noexcept override { return platform::WriteResult::Complete; }

    [[nodiscard]] runtime::CtrlC takeInterrupt() noexcept override { return runtime::CtrlC::NotPressed; }

    std::string output;
};

/// How a program ran.
struct Ran
{
    std::string output;      ///< What it printed, or why it did not run.
    uint32_t left = 0;       ///< How many counted values it left over.
    double milliseconds = 0; ///< How long it took, without compiling it.
};

using Compile = std::expected<codegen::CompiledModule, codegen::CompileError> (*)(typedtree::Tree const&);

std::expected<codegen::CompiledModule, codegen::CompileError> collected(typedtree::Tree const& tree)
{
    return codegen::compile(tree, {});
}

std::expected<codegen::CompiledModule, codegen::CompileError> counted(typedtree::Tree const& tree)
{
    return codegen::compileCounted(tree, {});
}

/// @return A module of the library.
std::expected<codegen::CompiledModule, std::string> libraryModule(std::string const& name, Compile compile)
{
    static auto const trees = frontend::lowerLibrary(frontend::builtInLibrary()).value();
    auto const tree = std::ranges::find(
        trees, name, [](typedtree::Tree const& each) { return codegen::libraryModuleOf(each.fileName()); });
    if (tree == trees.end())
        return std::unexpected { "no module " + name };
    return compile(*tree)
        .transform([&](codegen::CompiledModule module) {
            module.name = name;
            return module;
        })
        .transform_error(
            [&](codegen::CompileError const& error) { return std::format("{} in {}", error.message, name); });
}

/// Runs the modules of the library that a module needs.
std::expected<void, std::string> runLibrary(runtime::Session& session,
                                            std::span<std::string const> names,
                                            Compile compile,
                                            std::set<std::string>& done)
{
    for (auto const& name: names)
    {
        if (!done.insert(name).second)
            continue;
        auto module = libraryModule(name, compile);
        if (!module)
            return std::unexpected { std::move(module).error() };
        if (auto ran = runLibrary(session, module->imports, compile, done); !ran)
            return ran;
        if (auto const ending = session.run(*std::move(module)); !ending)
            return std::unexpected { ending.error() };
    }
    return {};
}

/// Runs a program of one file.
Ran run(std::string source, Compile compile)
{
    auto const files = core::platform::testing::InMemoryFileSystem {};
    auto modules = frontend::FileModuleSource { files, {} };
    auto text = frontend::testing::withEffects(std::move(source), modules, "/w/t.endo");
    auto checker =
        frontend::Checker { frontend::Catalogue::builtIn(), modules, frontend::DefaultEffectChecks };
    auto const checked = checker.check(std::move(text), "/w/t.endo");
    REQUIRE(checked.size() == 1);
    for (auto const& each: checked.front().diagnostics)
        if (each.severity == frontend::Severity::Error)
            FAIL(each.message);
    REQUIRE(checked.front().tree != nullptr);
    auto module = compile(*checked.front().tree);
    if (!module)
        return { .output = module.error().message };

    auto host = TestHost {};
    auto session = runtime::Session::create({}, host);
    REQUIRE(session.has_value());
    auto done = std::set<std::string> {};
    if (auto const ran = runLibrary(*session, module->imports, compile, done); !ran)
        FAIL("the library: " << ran.error());
    auto const start = std::chrono::steady_clock::now();
    auto const ending = session->run(*std::move(module));
    auto const time = std::chrono::duration<double, std::milli> { std::chrono::steady_clock::now() - start };
    if (!ending)
        FAIL("defect: " << ending.error());
    auto const left = session->countedObjects();
    REQUIRE(left.has_value());
    return { .output = host.output + (std::holds_alternative<runtime::Completed>(*ending) ? "" : "it failed"),
             .left = *left,
             .milliseconds = time.count() };
}

constexpr auto Lists = std::string_view { R"(
let rec turnOnto (behind: list<i64>) (xs: list<i64>): list<i64> =
    match xs with
    | [] -> behind
    | first :: rest -> turnOnto (first :: behind) rest
let rec mapOnto (taken: list<i64>) (f: i64 -> i64) (xs: list<i64>): list<i64> =
    match xs with
    | [] -> turnOnto [] taken
    | first :: rest -> mapOnto (f first :: taken) f rest
let rec filterOnto (taken: list<i64>) (isWanted: i64 -> bool) (xs: list<i64>): list<i64> =
    match xs with
    | [] -> turnOnto [] taken
    | first :: rest when isWanted first -> filterOnto (first :: taken) isWanted rest
    | _ :: rest -> filterOnto taken isWanted rest
let rec sumOnto (sum: i64) (xs: list<i64>): i64 =
    match xs with
    | [] -> sum
    | first :: rest -> sumOnto (sum + first) rest
let numbers (count: i64): list<i64> =
    let mut xs: list<i64> = []
    for i in 1 .. count do xs <- (count - i + 1) :: xs
    xs
)" };

constexpr auto Trees = std::string_view { R"(
type Tree = | Leaf | Node of Tree * i64 * Tree
let rec build (depth: i64): Tree =
    if depth == 0 then Leaf else Node (build (depth - 1), depth, build (depth - 1))
let rec total (tree: Tree): i64 =
    match tree with
    | Leaf -> 0
    | Node (left, value, right) -> total left + value + total right
)" };

constexpr auto Texts = std::string_view { R"(
let rec names (behind: list<str>) (count: i64): list<str> =
    if count == 0 then behind else names ($"name {count}" :: behind) (count - 1)
let rec lengthOf (sum: i64) (texts: list<str>): i64 =
    match texts with
    | [] -> sum
    | first :: rest -> lengthOf (sum + byte_length first) rest
)" };

constexpr auto Generic = std::string_view { R"(
let rec reverseOnto (behind: list<'a>) (xs: list<'a>): list<'a> =
    match xs with
    | [] -> behind
    | first :: rest -> reverseOnto (first :: behind) rest
let rec mapAll (taken: list<'b>) (f: 'a -> 'b) (xs: list<'a>): list<'b> =
    match xs with
    | [] -> reverseOnto [] taken
    | first :: rest -> mapAll (f first :: taken) f rest
let rec filterAll (taken: list<'a>) (f: 'a -> bool) (xs: list<'a>): list<'a> =
    match xs with
    | [] -> reverseOnto [] taken
    | first :: rest -> filterAll (if f first then first :: taken else taken) f rest
let rec foldAll (f: 's -> 'a -> 's) (state: 's) (xs: list<'a>): 's =
    match xs with
    | [] -> state
    | first :: rest -> foldAll f (f state first) rest
let rec has (wanted: 'a) (xs: list<'a>): bool =
    match xs with
    | [] -> false
    | first :: rest -> first == wanted || has wanted rest
let pairUp (a: 'a) (b: 'b): ('a, 'b) = (a, b)
let swap (pair: ('a, 'b)): ('b, 'a) =
    match pair with
    | (a, b) -> (b, a)
let twice (x: 'a): list<'a> = [x; x]
let ignoreIt (x: 'a): i64 = 1
let show (b: bool): i64 = if b then 1 else 0
let sum (xs: list<i64>): i64 = foldAll (fun (s: i64) (x: i64) -> s + x) 0 xs
let join (xs: list<str>): str = foldAll (fun (s: str) (x: str) -> $"{s},{x}") "" xs
)" };

/// A program with its functions in front.
std::string with(std::string_view functions, std::string_view statements)
{
    return std::format("{}{}", functions, statements);
}

} // namespace

TEST_CASE("Counted.a_browser_can_get_code_whose_memory_is_not_shared")
{
    using codegen::MemorySharing;
    auto const files = core::platform::testing::InMemoryFileSystem {};
    auto modules = frontend::FileModuleSource { files, {} };
    auto checker =
        frontend::Checker { frontend::Catalogue::builtIn(), modules, frontend::DefaultEffectChecks };
    auto const checked = checker.check("uses console\nprintln (length [1; 2])\n", "/w/t.endo");
    REQUIRE(checked.front().tree != nullptr);
    // The import as WebAssembly writes it: both names, a memory, and its limits, of which bit 1 is for
    // sharing.
    auto const importsMemory = [&](MemorySharing sharing, char limits) {
        auto const module = codegen::compileCounted(*checked.front().tree, {}, { .sharing = sharing });
        REQUIRE(module.has_value());
        auto const import = std::string { "\x06memory\x06memory\x02" } + limits;
        return !std::ranges::search(std::as_bytes(std::span { module->bytes }),
                                    std::as_bytes(std::span { import }))
                    .empty();
    };
    CHECK(importsMemory(MemorySharing::Shared, '\x03'));
    CHECK(importsMemory(MemorySharing::Unshared, '\x01'));
    CHECK_FALSE(importsMemory(MemorySharing::Unshared, '\x03'));
}

TEST_CASE("Counted.programs_give_the_same_with_both_kinds_of_memory_and_leave_nothing")
{
    auto const source = GENERATE(
        with("", "println (1 + 2)\n"),
        with("",
             "let f (x: i64): i64 = if x > 3 && x < 9 || x == 1 then x * 2 else x\nprintln (f 4)\nprintln (f "
             "9)\n"),
        with(Lists, "println (sumOnto 0 (numbers 100))\n"),
        with(Lists, "println (sumOnto 0 (mapOnto [] (fun (x: i64) -> x * 2) (numbers 100)))\n"),
        with(Lists, "println (sumOnto 0 (filterOnto [] (fun (x: i64) -> x % 3 == 0) (numbers 100)))\n"),
        // Used twice, never, and only on one of two ways.
        with(Lists, "let f (xs: list<i64>): i64 = sumOnto 0 xs + sumOnto 1 xs\nprintln (f (numbers 10))\n"),
        with(Lists, "let f (xs: list<i64>) (n: i64): i64 = n\nprintln (f (numbers 10) 3)\n"),
        with(Lists,
             "let f (xs: list<i64>) (b: bool): i64 = if b then sumOnto 0 xs else 7\n"
             "println (f (numbers 10) true)\nprintln (f (numbers 10) false)\n"),
        with(Lists,
             "let f (xs: list<i64>) (b: bool): bool = b && sumOnto 0 xs > 3\n"
             "let show (b: bool): i64 = if b then 1 else 0\n"
             "println (show (f (numbers 10) true))\nprintln (show (f (numbers 10) false))\n"),
        // In a loop, and in a variable that changes.
        with(Lists,
             "let f (n: i64): i64 =\n    let xs = numbers 5\n    let mut sum = 0\n"
             "    for i in 1 .. n do sum <- sum + sumOnto i xs\n    sum\nprintln (f 4)\nprintln (f 0)\n"),
        with(Lists,
             "let f (n: i64): i64 =\n    let mut xs = numbers 5\n"
             "    for i in 1 .. n do xs <- mapOnto [] (fun (x: i64) -> x + 1) xs\n    sumOnto 0 xs\n"
             "println (f 4)\nprintln (f 0)\n"),
        with(Lists,
             "let f (n: i64): i64 =\n    let mut xs = numbers 5\n    xs <- numbers n\n    xs <- numbers 2\n  "
             "  n\n"
             "println (f 4)\n"),
        // Patterns that look deeper, and that fail in the middle.
        with(Lists,
             "let f (xs: list<i64>): i64 =\n    match xs with\n    | [] -> 0\n    | [one] -> one\n"
             "    | 1 :: second :: _ -> second\n    | first :: rest when first > 5 -> sumOnto 0 rest\n    | "
             "all -> sumOnto 100 all\n"
             "println (f [])\nprintln (f [4])\nprintln (f [1; 2; 3])\nprintln (f [6; 2; 3])\nprintln (f [2; "
             "2; 3])\n"),
        with(Lists,
             "let f (pair: (list<i64>, i64)): i64 =\n    match pair with\n    | (a :: _, 1) -> a\n    | "
             "(xs, n) -> sumOnto n xs\n"
             "println (f ([5; 6], 1))\nprintln (f ([5; 6], 2))\nprintln (f ([], 1))\n"),
        with(Lists,
             "let f (xs: list<list<i64>>): i64 =\n    match xs with\n    | inner :: _ -> sumOnto 0 inner\n   "
             " | [] -> 0\n"
             "println (f [numbers 3; numbers 4])\n"),
        with("", "println \"hello\"\nprintln \"\"\n"),
        with("",
             "let greet (name: str) (n: i64): str = $\"hello {name}, {n} times\"\nprintln (greet \"Ada\" 3)\n"
             "println (byte_length (greet \"Grace\" 40))\n"),
        with("",
             "let twice (s: str): str = $\"{s}{s}\"\nlet quiet (s: str): i64 = 1\nprintln (twice (twice "
             "(twice \"abcdefg\")))\n"
             "println (quiet (twice \"a\"))\n"),
        with("",
             "let which (s: str): i64 =\n    match s with\n    | \"one\" -> 1\n    | \"\" -> 0\n    | other "
             "-> byte_length other\n"
             "println (which \"one\")\nprintln (which \"\")\nprintln (which \"three\")\n"),
        with("",
             "let show (b: bool): i64 = if b then 1 else 0\nlet f (a: str) (b: str): i64 =\n"
             "    show (a == b) + 2 * show (a != b) + 4 * show (a < b) + 8 * show (a <= b) + 16 * show (a > "
             "b)\n"
             "println (f \"a\" \"ab\")\nprintln (f \"b\" \"ab\")\nprintln (f \"ab\" \"ab\")\n"),
        with("", "let shout (s: str): str = toUpper s\nprintln (shout $\"abc{1}\")\n"),
        with("",
             "let f (n: i64): str = $\"<{n}>\"\nprintln (f 0)\nprintln (f 7)\nprintln (f (0 - 10))\nprintln "
             "(f 9223372036854775807)\n"
             "println (f (0 - 9223372036854775807 - 1))\nlet g (a: i8) (b: u8) (c: u64): str = $\"{a} {b} "
             "{c}\"\n"
             "println (g (i8 (0 - 128)) (u8 255) (u64 9223372036854775807 + u64 5))\n"),
        // One that is larger than what the heap of a thread has.
        with("",
             "let rec grow (s: str) (n: i64): str = if n == 0 then s else grow $\"{s}{s}\" (n - 1)\nprintln "
             "(byte_length (grow \"0123456789\" 12))\n"
             "println (byte_length (grow \"0123456789\" 8))\n"),
        with(Texts,
             "println (lengthOf 0 (names [] 50))\nlet f (xs: list<str>): str =\n    match xs with\n    | a "
             ":: \"name 2\" :: _ -> a\n    | _ -> \"none\"\n"
             "println (f (names [] 3))\nprintln (f [])\n"),
        // Functions for any type.
        with(Generic,
             "println (sum (mapAll [] (fun (x: i64) -> x * 2) [1; 2; 3]))\n"
             "println (join (mapAll [] (fun (x: i64) -> $\"n{x}\") [1; 2; 3]))\n"
             "println (sum (mapAll [] (fun (s: str) -> byte_length s) [\"a\"; \"bc\"]))\n"),
        with(Generic,
             "println (join (filterAll [] (fun (s: str) -> s != \"b\") [\"a\"; \"b\"; $\"c{1}\"]))\n"
             "println (sum (filterAll [] (fun (x: i64) -> x > 1) [1; 2; 3]))\n"),
        with(Generic,
             "println (show (has 2 [1; 2]))\nprintln (show (has $\"b{1}\" [\"a\"; \"b1\"]))\nprintln (show "
             "(has [1] [[]; [2]]))\n"
             "println (show (has (Some \"x\") [None; Some $\"{\"x\"}\"]))\nprintln (show (has 1.5 [0.5; "
             "1.5]))\n"),
        with(Generic,
             "let f (n: i64): str =\n    match swap (pairUp n $\"t{n}\") with\n    | (text, number) -> "
             "$\"{text} {number}\"\n"
             "println (f 3)\nprintln (ignoreIt $\"x{1}\" + ignoreIt 4 + ignoreIt (twice (twice \"a\")))\n"),
        with(Generic,
             "let nested (xs: list<list<str>>): list<str> = mapAll [] join xs\n"
             "println (join (nested (twice (twice $\"q{7}\"))))\n"
             "println (sum (mapAll [] ignoreIt (twice [$\"q{7}\"])))\n"),
        with(Generic,
             "let small (x: i8): bool = x < i8 0\nprintln (show (small (foldAll (fun (s: i8) (x: i8) -> x) "
             "(i8 1) [i8 3; i8 (0 - 5)])))\n"
             "let half (x: f64): f64 = x / 2.0\nprintln (show (foldAll (fun (s: f64) (x: f64) -> s + x) 0.0 "
             "(mapAll [] half [1.0; 2.0]) == 1.5))\n"),
        with(Generic,
             "type Tree<'a> = | Leaf | Node of Tree<'a> * 'a * Tree<'a>\n"
             "let rec insert (less: 'a -> 'a -> bool) (x: 'a) (t: Tree<'a>): Tree<'a> =\n    match t "
             "with\n    | Leaf -> Node (Leaf, x, Leaf)\n"
             "    | Node (l, v, r) -> if less x v then Node (insert less x l, v, r) else Node (l, v, insert "
             "less x r)\n"
             "let rec walk (behind: list<'a>) (t: Tree<'a>): list<'a> =\n    match t with\n    | Leaf -> "
             "behind\n    | Node (l, v, r) -> walk (v :: walk behind r) l\n"
             "let sorted (xs: list<str>): Tree<str> = foldAll (fun (t: Tree<str>) (x: str) -> insert (fun "
             "(a: str) (b: str) -> a < b) x t) Leaf xs\n"
             "println (join (walk [] (sorted [\"c\"; \"a\"; $\"b{1}\"])))\n"
             "println (show (sorted [\"a\"] == sorted [$\"{\"a\"}\"]))\nprintln (show (sorted [\"a\"; \"b\"] "
             "== sorted [\"b\"; \"a\"]))\n"),
        // The library, which is compiled in the same way.
        with("let join (xs: list<str>): str = fold \"\" (fun (s: str) (x: str) -> $\"{s},{x}\") xs\nlet add "
             "(xs: list<i64>): i64 = fold 0 (fun (s: i64) (x: i64) -> s * 10 + x) xs\n",
             "println (length [1; 2; 3])\nprintln (add (map (fun x -> x + 1) [1; 2; 3]))\nprintln (add "
             "(filter (fun x -> x != 2) [1; 2; 3]))\nprintln (add (reverse [1; 2; 3]))\n"),
        with("let join (xs: list<str>): str = fold \"\" (fun (s: str) (x: str) -> $\"{s},{x}\") xs\nlet add "
             "(xs: list<i64>): i64 = fold 0 (fun (s: i64) (x: i64) -> s * 10 + x) xs\n",
             "println (join (sort [\"c\"; $\"b{1}\"; \"a\"]))\nprintln (add (sortBy (fun x -> 0 - x) [2; 3; "
             "1; 3]))\nprintln (add (distinct [1; 2; 1; 3; 2]))\n"),
        with("let join (xs: list<str>): str = fold \"\" (fun (s: str) (x: str) -> $\"{s},{x}\") xs\nlet add "
             "(xs: list<i64>): i64 = fold 0 (fun (s: i64) (x: i64) -> s * 10 + x) xs\n",
             "let show (group: (i64, list<str>)): str =\n    match group with\n    | (key, texts) -> "
             "$\"{key}:{join texts}\"\nprintln (join (map show (groupBy (fun (s: str) -> byte_length s) "
             "[\"a\"; \"bb\"; $\"{1}\"; \"cc\"])))\n"),
        with("let join (xs: list<str>): str = fold \"\" (fun (s: str) (x: str) -> $\"{s},{x}\") xs\nlet add "
             "(xs: list<i64>): i64 = fold 0 (fun (s: i64) (x: i64) -> s * 10 + x) xs\n",
             "println (add (map (fun (p: (i64, i64)) -> fst p * snd p) (zip [1; 2; 3] [3; 2])))\nprintln "
             "(add (flatten [[1; 2]; []; [3]]))\nprintln (add (take 2 [1; 2; 3]))\nprintln (add (drop 2 [1; "
             "2; 3]))\nprintln (join (replicate 3 $\"r{1}\"))\n"),
        with("let join (xs: list<str>): str = fold \"\" (fun (s: str) (x: str) -> $\"{s},{x}\") xs\nlet add "
             "(xs: list<i64>): i64 = fold 0 (fun (s: i64) (x: i64) -> s * 10 + x) xs\n",
             "let orNone (x: option<str>): str = Option.defaultValue \"none\" x\nprintln (orNone (head "
             "[$\"h{1}\"; \"b\"]))\nprintln (orNone (nth 5 [\"a\"]))\nprintln (orNone (last [\"a\"; "
             "$\"l{2}\"]))\nprintln (orNone (find (fun s -> s == \"b\") [\"a\"; \"b\"]))\nprintln (orNone "
             "(Option.map (fun (s: str) -> $\"{s}!\") (Some \"x\")))\nprintln (orNone (reduce (fun a b -> "
             "$\"{a}{b}\") [\"a\"; \"b\"; \"c\"]))\n"),
        with("let join (xs: list<str>): str = fold \"\" (fun (s: str) (x: str) -> $\"{s},{x}\") xs\nlet add "
             "(xs: list<i64>): i64 = fold 0 (fun (s: i64) (x: i64) -> s * 10 + x) xs\n",
             "let t = map (fun x -> $\"n{x}\") [1; 2]\neach (fun s -> println s) t\nlet show (b: bool): i64 "
             "= if b then 1 else 0\nprintln (show (exists (fun s -> s == \"n2\") t) + show (forall (fun s -> "
             "s == \"n2\") t))\n"),
        // Of a list that is turned around, another name can still have some or all cells.
        with(Generic,
             "let both (xs: list<str>): str =\n    let ys = \"0\" :: xs\n    let a = reverse ys\n    let b = "
             "map (fun s -> s) ys\n"
             "    $\"{join a} {join b} {join xs} {join (reverse a)}\"\nprintln (both [$\"a{1}\"; \"b\"])\n"),
        // What only the runtime of today makes or knows, and what it gives back.
        with("",
             "println [(1, \"a\"); (2, $\"b{1}\")]\nprintln (Some [1.5])\nlet none (): option<i64> = "
             "None\nprintln (none ())\n"
             "println (sort [3KB; 1MB; 20B])\nprintln (3KB < 1MB)\nprintln (max 5s "
             "1500ms)\n"),
        with("",
             "let f (xs: list<i64>): i64 = xs[1] + sum xs\nprintln (f [1 .. 4])\nprintln (split \",\" "
             "\"a,b\")\nprintln (checkedAdd 1 2)\n"),
        with("",
             "type Shape = | Dot | Box of i64 * str\ntype Pair = { a: Shape; b: list<Shape> }\n"
             "println { a = Dot; b = [Box (1, \"x\"); Dot] }\n"),
        // Bigints, which are objects, too.
        with(Generic,
             "let rec power (n: i64): bigint = if n == 0 then bigint 1 else bigint 10 * power (n - 1)\n"
             "println (power 30)\nprintln (sort [power 20; bigint 0 - power 21; bigint 3; bigint 0 - power "
             "20; power 20 + bigint 1])\n"
             "let f (x: bigint): str =\n    match x with\n    | 0 -> \"zero\"\n    | 100000000000000000000 "
             "-> \"big\"\n    | y -> $\"{y + bigint 1}\"\n"
             "println (f (power 20))\nprintln (f (power 1 - power 1))\nprintln (f (bigint 7))\n"
             "println (show (has (power 25) [power 24; power 25]))\nprintln (Some (power 22), power 1 < "
             "power 2)\n"),
        with("",
             "let f (b: bool): i64 =\n    match b with\n    | true -> 1\n    | false -> 2\nprintln (f "
             "true)\nprintln (f false)\n"),
        // Loops, also those that end early.
        with(Generic,
             "let f (xs: list<str>): str =\n    let mut all = \"\"\n    for x in xs do\n        if x == "
             "\"skip\" then continue\n        if x == \"stop\" then break\n        all <- $\"{all}{x}\"\n    "
             "all\nprintln (f [\"a\"; \"skip\"; $\"b{1}\"; \"stop\"; \"c\"])\nprintln (f [])\n"),
        with(Generic,
             "let f (xs: list<list<str>>) (last: str): i64 =\n    let mut n = 0\n    for inner in xs do\n    "
             "    for x in inner do\n            if x == last then break\n            n <- n + byte_length "
             "x\n    n\nprintln (f [[\"a\"; \"bb\"]; [$\"c{1}\"; \"bb\"; \"d\"]] \"bb\")\n"),
        with(Generic,
             "let f (n: i64) (text: str): i64 =\n    let xs = twice text\n    let mut i = 0\n    while i < n "
             "do\n        if i == 3 then break\n        i <- i + 1\n    if i > 100 then i "
             "else i + ignoreIt xs\nprintln (f 2 $\"a{1}\")\nprintln (f 0 \"b\")\nprintln (f 9 \"b\")\n"),
        with(Generic,
             "let f (n: i64) (text: str): i64 =\n    let mut i = 0\n    while i < n && byte_length text > 0 "
             "do\n        i <- i + 1\n        if i == 2 then break\n    i\nprintln (f 5 $\"a{1}\")\nprintln "
             "(f 1 $\"a{1}\")\n"),
        // Patterns with several ways to match.
        with(Generic,
             "let f (x: result<str, (i64, str)>): str =\n    match x with\n    | Ok text | Error (_, text) "
             "when byte_length text > 1 -> text\n    | Ok _ | Error (1, _) -> \"short\"\n    | _ -> "
             "\"other\"\nprintln (f (Ok $\"ok{1}\"))\nprintln (f (Error (1, $\"no{1}\")))\nprintln (f (Error "
             "(1, \"n\")))\nprintln (f (Error (2, \"n\")))\n"),
        with(
            Generic,
            "let half (n: i64): result<i64, str> = if n % 2 == 0 then Ok (n / 2) else Error $\"{n} is odd\"\n"
            "let glue (a: str) (n: i64) (b: list<str>): str = $\"{a}{n}{join b}\"\n"
            "let f (n: i64) (t: str): result<str, str> =\n    let g = fun (a: str) (n: i64) -> glue a n [a]\n"
            "    Ok (glue $\"{t}1\" ((half n) ?) [g $\"{t}2\" ((half (n / 2)) ?); t])\n"
            "let show (x: result<str, str>): str =\n    match x with\n    | Ok s -> s\n    | Error s -> s\n"
            "println (show (f 8 $\"t{1}\"))\nprintln (show (f 6 $\"t{1}\"))\nprintln (show (f 5 $\"t{1}\"))\n"
            "let h (n: i64): result<list<i64>, str> = Ok [sum [1; 2]; (half n) ?; sum [3; (half (n + 1)) "
            "?]]\nprintln (h 1)\nprintln (h 2)\n"),
        // Early exits.
        with(Generic,
             "let half (n: i64): result<i64, str> = if n % 2 == 0 then Ok (n / 2) else Error $\"{n} is "
             "odd\"\nlet f (n: i64) (text: str): result<str, str> =\n    let a = (half n) ?\n    let pair = "
             "(text, $\"{a}{text}\")\n    let b = (half a) ?\n    Ok $\"{text}{b}{snd pair}\"\nlet show (x: "
             "result<str, str>): str =\n    match x with\n    | Ok s -> s\n    | Error s -> s\nprintln (show "
             "(f 8 $\"t{1}\"))\nprintln (show (f 6 $\"t{1}\"))\nprintln (show (f 5 $\"t{1}\"))\n"),
        with(Generic,
             "let half (n: i64): result<i64, str> = if n % 2 == 0 then Ok (n / 2) else Error $\"{n} is "
             "odd\"\nlet f (xs: list<i64>): str =\n    try\n        let mut all = \"\"\n        for x in xs "
             "do all <- $\"{all}{(half x) ?}\"\n        all\n    with\n    | Error text -> $\"failed: "
             "{text}\"\nprintln (f [2; 4])\nprintln (f [2; 3; 4])\n"),
        // What runs at the end, whichever way that comes.
        with(Generic,
             "let half (n: i64): result<i64, str> = if n % 2 == 0 then Ok (n / 2) else Error $\"{n} is "
             "odd\"\nlet show2 (x: result<str, str>): str =\n    match x with\n    | Ok s -> s\n    | Error "
             "s -> s\nlet f (n: i64) (text: str): result<str, str> =\n    let xs = twice text\n    let mut "
             "log = \"\"\n    try\n        log <- $\"{text}{(half n) ?}\"\n        Ok $\"{log}{join xs}\"\n  "
             "  finally\n        println $\"end {log} {join xs}\"\nprintln (show2 (f 4 $\"a{1}\"))\nprintln "
             "(show2 (f 3 $\"a{1}\"))\n"),
        with(Generic,
             "let half (n: i64): result<i64, str> = if n % 2 == 0 then Ok (n / 2) else Error $\"{n} is "
             "odd\"\nlet f (xs: list<i64>) (text: str): str =\n    let mut all = \"\"\n    for x in xs do\n  "
             "      let note = $\"{text}{x}\"\n        try\n            if x == 3 then continue\n            "
             "if x == 5 then break\n            all <- $\"{all}{note}\"\n        finally\n            "
             "println note\n    all\nprintln (f [1; 3; 4; 5; 6] $\"n{0}\")\n"),
        with(Generic,
             "own type Device closed by Device.close = { name: str }\nmodule Device =\n    let open (name: "
             "str): Device = { name = name }\n    let close (device: own Device): unit = println $\"close "
             "{device.name}\"\nlet half (n: i64): result<i64, str> = if n % 2 == 0 then Ok (n / 2) else "
             "Error $\"{n} is odd\"\nlet show2 (x: result<str, str>): str =\n    match x with\n    | Ok s -> "
             "s\n    | Error s -> s\nlet f (n: i64): result<str, str> =\n    let a = Device.open $\"a{n}\"\n "
             "   let b = Device.open $\"b{n}\"\n    let h = (half n) ?\n    Ok "
             "$\"{a.name}{b.name}{h}\"\nprintln (show2 (f 2))\nprintln (show2 (f 3))\nlet g (n: i64): unit "
             "=\n    let a = Device.open $\"c{n}\"\n    if n > 1 then Device.close a\ng 1\ng 2\n"),
        // Top-level values that change.
        with(Generic,
             "let mut t = [\"a\"]\nlet add (s: str): unit = t <- s :: t\nadd $\"b{1}\"\nt <- reverseOnto t "
             "t\nprintln (join t)\n"
             "let mut n = 1\nn <- n + 1\nprintln n\nfor i in 1 .. 3 do t <- [$\"{i}{join t}\"]\nprintln "
             "(join t)\n"),
        // Cells, and values that are computed when they are needed.
        with(Generic,
             "let f (text: str): str =\n    let cell = ref [text]\n    let add = fun (s: str) -> cell.value "
             "<- s :: cell.value\n    add \"b\"\n    add $\"c{1}\"\n    let copy = cell\n    copy.value <- "
             "twice $\"{join cell.value}!\"\n    join cell.value\nprintln (f $\"a{1}\")\nlet g (n: i64): i64 "
             "=\n    let count = ref 0\n    for i in 1 .. n do count.value <- count.value + i\n    "
             "count.value\nprintln (g 4)\n"),
        with(Generic,
             "let f (text: str) (b: bool): str =\n    let late = lazy $\"{text}{byte_length text}\"\n    let "
             "other = lazy [text]\n    if b then $\"{force late}{force late}{join (force other)}\" else "
             "text\nprintln (f $\"a{1}\" true)\nprintln (f $\"a{1}\" false)\nlet number = lazy (2 + "
             "3)\nprintln (force number + force number)\n"),
        with(Generic,
             "type Shape = | Round of name: str * size: i64 | Flat of size: i64 * name: str\nlet sizeOf (s: "
             "Shape): i64 = s.size\nlet nameOf (s: Shape): str = s.name\nlet a (n: i64): Shape = if n > 1 "
             "then Round ($\"r{n}\", n) else Flat (n, $\"f{n}\")\nprintln $\"{sizeOf (a 1)} {nameOf (a 1)} "
             "{sizeOf (a 5)} {nameOf (a 5)}\"\n"),
        // Values of any type for the runtime.
        with(Generic,
             "each println [1; 2]\neach println [$\"a{1}\"; \"b\"]\neach println [Some 1.5; None]\nlet tell "
             "(x: 'a): str = toText [(x, Some x)]\nprintln (tell 3)\nprintln (tell $\"t{1}\")\nprintln (tell "
             "[i8 1; i8 2])\nprintln (tell ())\nprintln (tell (bigint 7))\nprintln (tell true)\nprintln "
             "(tell 3KB)\n"),
        with(Generic,
             "type Tree<'a> = | Leaf | Node of Tree<'a> * 'a * Tree<'a>\ntype Pair<'a, 'b> = { one: 'a; two: "
             "list<'b>; both: option<('a, 'b)> }\nlet show3 (x: 'a) (y: 'b): str = toText { one = x; two = "
             "[y]; both = Some (x, y) }\nprintln (show3 1 \"a\")\nprintln (show3 (Node (Leaf, \"x\", Leaf)) "
             "[2.5])\nlet many (x: 'a): unit = println (Node (Node (Leaf, x, Leaf), x, Leaf))\nmany 4\nmany "
             "$\"m{4}\"\n"),
        // Sequences.
        with(Generic,
             "let words (a: str) (n: i64): seq<str> = seq {\n    let first = $\"{a}{n}\"\n    yield first\n  "
             "  for i in 1 .. n do\n        let here = $\"{i}{a}\"\n        if i % 2 == 0 then yield here "
             "else yield $\"{here}{first}\"\n        yield $\"<{here}>\"\n    yield! [a; first]\n    yield "
             "$\"end{n}\"\n}\nprintln (join (Seq.toList (words $\"x{1}\" 4)))\nprintln (join (Seq.take 3 "
             "(words $\"y{2}\" 4)))\nlet f (n: i64): str =\n    let mut all = $\"{n}\"\n    for w in words "
             "\"z\" n do\n        if byte_length w > 5 then break\n        all <- $\"{all}{w}\"\n    "
             "all\nprintln (f 3)\nprintln (f 11)\n"),
        with(Generic,
             "let filterSome (xs: list<option<str>>): list<str> =\n    let mut found = []\n    for x in xs "
             "do match x with | Some s -> found <- s :: found | None -> ()\n    found\nlet some (xs: "
             "list<option<str>>): seq<str> = seq {\n    for x in xs do\n        match x with\n        | Some "
             "s when byte_length s > 2 -> yield $\"{s}!\"\n        | Some s ->\n            yield s\n        "
             "    yield $\"{s}{s}\"\n        | None -> ()\n    yield! xs |> filterSome\n}\nprintln (join "
             "(Seq.toList (some [Some $\"a{1}\"; None; Some $\"b{22}\"])))\nprintln (join (Seq.take 2 (some "
             "[Some $\"a{1}\"; None; Some $\"b{22}\"])))\n"),
        with(Generic,
             "let twiceAll (xs: seq<'a>): seq<'a> = seq {\n    for x in xs do\n        yield x\n        "
             "yield x\n    yield! xs\n    ()\n}\nlet rec count (n: i64): seq<str> = seq {\n    yield "
             "$\"n{n}\"\n    if n > 0 then yield! count (n - 1)\n}\nprintln (join (Seq.toList (twiceAll "
             "(count 3))))\nprintln (join (Seq.take 5 (twiceAll (count 3))))\nprintln (byte_length (join "
             "(Seq.toList (count 20000))))\nprintln (Seq.toList (twiceAll (seq { yield 1; yield 2 })))\n"),
        // Elements of buffers, by each way that the compiler has for them.
        with("",
             "type Pair = { name: str; items: list<i64> }\n"
             "\n"
             "let fill (b: mut Buffer<'a>) (xs: list<'a>): unit =\n"
             "    for x in xs do\n"
             "        Buffer.append (mut b) x\n"
             "\n"
             "let takeLast (b: mut Buffer<'a>): option<'a> = Buffer.pop (mut b)\n"
             "\n"
             "let texts (n: i64): unit =\n"
             "    let mut b = Buffer.ofList [$\"first {n}\"]\n"
             "    for i in 1..20 do\n"
             "        Buffer.append (mut b) $\"text {i} of {n}\"\n"
             "    match Buffer.get b 3 with\n"
             "    | Some x -> println (x, x)\n"
             "    | None -> println \"none\"\n"
             "    match Buffer.get b 3 with\n"
             "    | Some _ -> println \"there\"\n"
             "    | None -> println \"none\"\n"
             "    match Buffer.get b 21 with\n"
             "    | Some x -> println x\n"
             "    | _ -> println \"none\"\n"
             "    match Buffer.get b -1 with\n"
             "    | Some x -> println x\n"
             "    | None -> println \"none\"\n"
             "    for i in 1..18 do\n"
             "        match Buffer.pop (mut b) with\n"
             "        | Some _ -> ()\n"
             "        | None -> println \"too few\"\n"
             "    println (\n"
             "        Buffer.set (mut b) 1 $\"new {n}\",\n"
             "        Buffer.set (mut b) 3 $\"lost {n}\",\n"
             "        Buffer.set (mut b) -1 \"lost\"\n"
             "    )\n"
             "    println (\n"
             "        Buffer.swap (mut b) 0 2,\n"
             "        Buffer.swap (mut b) 0 3,\n"
             "        Buffer.swap (mut b) -1 0,\n"
             "        Buffer.swap (mut b) 1 1\n"
             "    )\n"
             "    println (Buffer.toList b)\n"
             "    let kept = Buffer.get b 0\n"
             "    println (Buffer.pop (mut b))\n"
             "    println kept\n"
             "    println (takeLast (mut b), Buffer.toList b)\n"
             "    println (Buffer.length b)\n"
             "    match Buffer.pop (mut b) with\n"
             "    | Some x -> println x\n"
             "    | None -> println \"empty\"\n"
             "    match Buffer.pop (mut b) with\n"
             "    | Some x -> println x\n"
             "    | None -> println \"empty\"\n"
             "\n"
             "let records (): unit =\n"
             "    let mut b = Buffer.make 2 { name = \"same\"; items = [1; 2] }\n"
             "    let one = { name = \"one\"; items = [3] }\n"
             "    Buffer.append (mut b) one\n"
             "    Buffer.append (mut b) { one with name = \"two\" }\n"
             "    match Buffer.pop (mut b) with\n"
             "    | Some p -> println (p.name, p.items, one)\n"
             "    | None -> ()\n"
             "    match Buffer.get b 1 with\n"
             "    | Some p ->\n"
             "        Buffer.append (mut b) p\n"
             "        println p.name\n"
             "    | None -> ()\n"
             "    println (Buffer.toList b)\n"
             "\n"
             "let numbers (): unit =\n"
             "    let mut small = Buffer.make 0 (i8 0)\n"
             "    let mut wide = Buffer.make 0 (u32 0)\n"
             "    let mut floats = Buffer.make 0 (f32 0.0)\n"
             "    let mut flags = Buffer.make 0 false\n"
             "    let mut units = Buffer.make 0 ()\n"
             "    let mut options: Buffer<option<i64>> = Buffer.ofList []\n"
             "    for i in 1..100 do\n"
             "        Buffer.append (mut small) (i8 (i - 101))\n"
             "        Buffer.append (mut wide) (u32 (4294967295 - i))\n"
             "        Buffer.append (mut floats) (f32 i / f32 4.0)\n"
             "        Buffer.append (mut flags) (i % 3 == 0)\n"
             "        Buffer.append (mut units) ()\n"
             "        Buffer.append (mut options) (if i % 2 == 0 then Some i else None)\n"
             "    match Buffer.get small 0 with\n"
             "    | Some x -> println x\n"
             "    | None -> ()\n"
             "    match Buffer.pop (mut small) with\n"
             "    | Some x -> println x\n"
             "    | None -> ()\n"
             "    match Buffer.get wide 0 with\n"
             "    | Some x -> println x\n"
             "    | None -> ()\n"
             "    match Buffer.pop (mut wide) with\n"
             "    | Some x -> println x\n"
             "    | None -> ()\n"
             "    match Buffer.get floats 2 with\n"
             "    | Some x -> println x\n"
             "    | None -> ()\n"
             "    match Buffer.get flags 2 with\n"
             "    | Some x -> println x\n"
             "    | None -> ()\n"
             "    match Buffer.get units 2 with\n"
             "    | Some x -> println x\n"
             "    | None -> ()\n"
             "    match Buffer.pop (mut units) with\n"
             "    | Some x -> println x\n"
             "    | None -> ()\n"
             "    match Buffer.get options 0 with\n"
             "    | Some x -> println x\n"
             "    | None -> println \"none\"\n"
             "    match Buffer.pop (mut options) with\n"
             "    | Some x -> println x\n"
             "    | None -> println \"none\"\n"
             "    println (Buffer.length small, Buffer.length units)\n"
             "\n"
             "let general (): unit =\n"
             "    let mut b: Buffer<str> = Buffer.ofList []\n"
             "    fill (mut b) [\"a\"; \"b\"; \"c\"]\n"
             "    println (takeLast (mut b), Buffer.toList b)\n"
             "    let mut n: Buffer<i64> = Buffer.ofList []\n"
             "    fill (mut n) [1; 2; 3]\n"
             "    println (takeLast (mut n), Buffer.toList n)\n"
             "\n"
             "texts 1\n"
             "texts 2\n"
             "records ()\n"
             "numbers ()\n"
             "general ()\n"
             "\n"
             "let t = Buffer.ofList [$\"{\"top\"} level\"; \"two\"]\n"
             "for i in 1..3 do\n"
             "    match Buffer.get t (i - 1) with\n"
             "    | Some x -> println (x, x)\n"
             "    | None -> println \"none\"\n"
             "println (Buffer.length t, Buffer.toList t, Buffer.get t 0)\n"),
        // Values that occur more than once.
        with("",
             "let run (n: i64): unit =\n"
             "    let texts = map (fun x -> $\"t{x % n}\") [1 .. 50]\n"
             "    println (distinct texts)\n"
             "    println (groupBy (fun (x: str) -> x) texts)\n"
             "    println (groupBy byte_length texts)\n"
             "    println (distinct (map (fun x -> Some [x; $\"{x}!\"]) texts))\n"
             "    println (groupBy (fun x -> [x % 3]) [1 .. 20])\n"
             "    println (length (distinct (map (fun x -> (x, $\"{x}\")) [1 .. 300])))\n"
             "run 3\n"
             "run 7\n"),
        // More arguments than one call can give a function value, and a type with many parts.
        with("",
             "let f (a0: str) (a1: str) (a2: str) (a3: str) (a4: str) (a5: str) (a6: str) (a7: str) (a8: "
             "str) (a9: str) (a10: str) (a11: str) (a12: str) (a13: str): str = $\"{a0}{a11}{a12}{a13}\"\n"
             "let last (g0: 'a) (g1: 'a) (g2: 'a) (g3: 'a) (g4: 'a) (g5: 'a) (g6: 'a) (g7: 'a) (g8: 'a) (g9: "
             "'a) (g10: 'a) (g11: 'a) (g12: 'a) (g13: 'a) (g14: 'a) (g15: 'a) (g16: 'a) (g17: 'a) (g18: 'a) "
             "(g19: 'a) (g20: 'a) (g21: 'a) (g22: 'a) (g23: 'a) (g24: 'a) (g25: 'a): 'a = g25\n"
             "let run (n: i64): unit =\n"
             "    let whole = f\n"
             "    let some = whole $\"x{n}\" \"b\" \"c\"\n"
             "    println (some \"d\" \"e\" \"f\" \"g\" \"h\" \"i\" \"j\" \"k\" $\"y{n}\" $\"z{n}\" "
             "$\"w{n}\")\n"
             "    let most = some \"d\" \"e\" \"f\" \"g\" \"h\" \"i\" \"j\" \"k\" $\"l{n}\" \"m\"\n"
             "    println (most $\"n{n}\")\n"
             "    println (most $\"o{n}\")\n"
             "    let never = whole $\"q{n}\" $\"r{n}\"\n"
             "    let pick = last\n"
             "    println (pick $\"p{n}\" $\"p{n}\" $\"p{n}\" $\"p{n}\" $\"p{n}\" $\"p{n}\" $\"p{n}\" "
             "$\"p{n}\" $\"p{n}\" $\"p{n}\" $\"p{n}\" $\"p{n}\" $\"p{n}\" $\"p{n}\" $\"p{n}\" $\"p{n}\" "
             "$\"p{n}\" $\"p{n}\" $\"p{n}\" $\"p{n}\" $\"p{n}\" $\"p{n}\" $\"p{n}\" $\"p{n}\" $\"p{n}\" "
             "$\"p{n}\")\n"
             "    let count = last\n"
             "    println (count 0 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20 21 22 23 24 25 + n)\n"
             "run 1\n"
             "run 22\n"),
        with("",
             "let same (a: 'a) (b: 'a): bool = a == b\n"
             "let t = (0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, $\"x{1}\")\n"
             "println (byte_length (if same t t then \"yes\" else \"no\"))\n"),
        // Buffers.
        with("",
             "let f (n: i64): i64 =\n    let text = $\"a{n}\"\n    let same = Buffer.make 1000 text\n    let "
             "none = "
             "Buffer.make 0 text\n    let lists = Buffer.make 3 [text; text]\n    Buffer.length same + "
             "Buffer.length none + Buffer.length lists + byte_length text\nprintln (f 1)\nprintln (f 22)\n"),
        with(Generic,
             "let f (n: i64): str =\n    let mut words = Buffer.make 2 $\"a{n}\"\n    for i in 1 .. 20 do "
             "Buffer.append (mut words) $\"b{i}\"\n    let _ = Buffer.set (mut words) 1 $\"c{n}\"\n    let _ "
             "= Buffer.swap (mut words) 0 5\n    let last = Buffer.pop (mut words)\n    match last with\n    "
             "| Some text -> $\"{text}{Buffer.length words}{join (Buffer.toList words)}\"\n    | None -> "
             "\"none\"\nprintln (f 1)\nlet g (xs: list<'a>): list<'a> =\n    let mut all = Buffer.ofList "
             "xs\n    match Buffer.get all 0 with\n    | Some x -> Buffer.append (mut all) x\n    | None -> "
             "()\n    Buffer.toList all\nprintln (g [i8 -1; i8 2])\nprintln (g [f32 1.5; f32 2.5])\nprintln "
             "(g "
             "[$\"x{1}\"; \"y\"])\nprintln (g [true; false])\nprintln (g [[1]; [2]])\nprintln (g [u32 "
             "4000000000])\n"),
        // Function values that get fewer arguments than they take, or more.
        with(Generic,
             "let glue (a: str) (b: str) (c: str): str = $\"{a}{b}{c}\"\nlet give (x: 'a): 'a = x\nlet "
             "callWith (f: 'a -> 'b) (x: 'a): 'b = f x\nlet f (n: i64): str =\n    let whole = give glue\n   "
             " let one = whole $\"a{n}\"\n    let two = one $\"b{n}\"\n    let other = callWith one "
             "$\"c{n}\"\n    $\"{two \"x\"}{two \"y\"}{other \"z\"}{give glue \"1\" \"2\" \"3\"}\"\nprintln "
             "(f 1)\nlet later (a: str): (str -> str) =\n    let kept = $\"{a}!\"\n    fun b -> "
             "$\"{kept}{b}\"\nprintln (later $\"p{1}\" \"q\")\nlet g (n: i64): unit =\n    let both = give "
             "later\n    println (both $\"r{n}\" \"s\")\n    let adders: list<(i64 -> i64)> = mapAll [] (fun "
             "a -> fun b -> a * 10 + b) [n; 2]\n    for add in adders do println (add 5)\ng 2\nprintln (join "
             "(mapAll [] (later \"t\") [\"u\"; \"v\"]))\n"),
        // Threads and locks, which run here without any other thread.
        with(Generic,
             "let f (n: i64): str =\n    let kept = [$\"k{n}\"; \"x\"]\n    let all = Thread.map (fun s -> "
             "$\"{s}{join kept}\") [$\"a{n}\"; $\"b{n}\"; \"c\"]\n    let (left, right) = Thread.both (fun "
             "() -> kept) (fun () -> n + 1)\n    Thread.each (fun (s: str) -> ()) kept\n    $\"{join "
             "all}{join left}{right}{join kept}\"\nprintln (f 1)\nprintln (f 2)\n"),
        with(Generic,
             "let f (n: i64): str =\n    let names = Lock.make [$\"a{n}\"]\n    let count = Lock.change "
             "names (fun (xs: mut list<str>) ->\n        xs <- $\"b{n}\" :: xs\n        n)\n    let seen = "
             "Lock.read names (fun xs -> xs)\n    let again = Lock.read names (fun xs -> join xs)\n    "
             "Lock.change names (fun (xs: mut list<str>) -> xs <- [])\n    $\"{count}{join "
             "seen}{again}\"\nprintln (f 1)\n"),
        // Showing cells, lazy values and functions.
        with(Generic,
             "gc type Node = { name: str; next: ref<option<Node>> }\nlet f (n: i64): unit =\n    let cell = "
             "ref [$\"a{n}\"]\n    println cell\n    let late = lazy $\"b{n}\"\n    println late\n    "
             "println (force late)\n    println (fun (x: i64) -> x)\n    let last = { name = $\"c{n}\"; next "
             "= ref None }\n    let first = { name = $\"d{n}\"; next = ref (Some last) }\n    "
             "last.next.value <- Some first\n    println first\nprintln (toText "
             "(1, \"a\", 2.5, true, [1], ()))\nf 1\n"),
        // Local functions that call each other.
        with(Generic,
             "let f (n: i64): unit =\n    let text = $\"a{n}\"\n    let other = [$\"b{n}\"]\n    let rec "
             "even (k: i64): str = if k == 0 then $\"even {text}\" else odd (k - 1)\n    and odd (k: i64): "
             "str = if k == 0 then $\"odd {other}\" else even (k - 1)\n    and unused (k: i64): str = "
             "$\"{text}{even k}\"\n    println (even 5)\n    println (odd 5)\n    println (map even [1; "
             "2])\n    let rec one (k: i64): str = if k == 0 then text else two (k - 1)\n    and two (k: "
             "i64): str = one k\n    ()\nf 1\n"),
        // Function values that keep something.
        with(Generic,
             "let addAll (n: i64) (xs: list<i64>): list<i64> = mapAll [] (fun (x: i64) -> x + n) xs\n"
             "println (sum (addAll 10 [1; 2]))\nprintln (sum (addAll 10 []))\n"),
        with(Generic,
             "let tag (p: str) (xs: list<str>): list<str> =\n    let f = fun (x: str) -> $\"{p}{x}{p}\"\n    "
             "mapAll [] f (mapAll [] f xs)\n"
             "println (join (tag $\"<{1}>\" [\"a\"; $\"b{2}\"]))\n"),
        with(Generic,
             "let compose (f: 'b -> 'c uses none) (g: 'a -> 'b uses none): 'a -> 'c = fun x -> f (g x)\n"
             "let h (n: i64): i64 = (compose (fun (s: str) -> byte_length s) (fun (x: i64) -> $\"{x}!\")) "
             "n\nprintln (h 123)\n"),
        with(Generic,
             "let has2 (wanted: 'a) (xs: list<'a>): list<'a> = filterAll [] (fun x -> x == wanted) xs\n"
             "println (join (has2 $\"b{1}\" [\"a\"; \"b1\"; \"b1\"]))\nprintln (sum (has2 3 [3; 4; 3]))\n"),
        with(Generic,
             "let count (n: i64) (step: i64): i64 =\n    let rec go (left: i64) (sum: i64): i64 = if left == "
             "0 then sum else go (left - 1) (sum + step)\n    go n 0\n"
             "println (count 100000 3)\n"),
        with(Generic,
             "let repeat (text: str) (n: i64): list<str> =\n    let rec go (left: i64): list<str> = if left "
             "== 0 then [] else $\"{text}{left}\" :: go (left - 1)\n"
             "    if n < 0 then [] else go n\nprintln (join (repeat $\"r{1}\" 3))\nprintln (join (repeat "
             "$\"r{1}\" (0 - 1)))\n"),
        with(Generic,
             "let addTo (a: i64) (b: i64): i64 = a + b\nlet wrap (a: str) (b: str) (c: str): str = "
             "$\"{a}{b}{c}\"\n"
             "println (sum (mapAll [] (addTo 5) [1; 2]))\nprintln (join (mapAll [] (wrap $\"({1}\" \"-\") "
             "[\"x\"; $\"y{2}\"]))\n"),
        with(Generic,
             "let f (b: bool) (text: str): i64 =\n    let g = fun (x: i64) -> x + byte_length text\n    if b "
             "then g 1 else 0\n"
             "println (f true $\"a{1}\")\nprintln (f false $\"a{1}\")\n"),
        with(Generic,
             "let all (fs: list<(i64 -> i64)>) (x: i64): i64 =\n    match fs with\n    | f :: g :: _ -> f (g "
             "x)\n    | _ -> 0\n"
             "let make (n: i64): list<(i64 -> i64)> = [(fun (x: i64) -> x * n); (fun (x: i64) -> x + "
             "n)]\nprintln (all (make 3) 4)\n"),
        // Records, options and results.
        with("",
             "type Point = { name: str; x: i64; tags: list<str> }\n"
             "let make (n: i64): Point = { x = n; tags = [$\"t{n}\"; \"end\"]; name = $\"p{n}\" }\n"
             "let rename (p: Point): Point = { p with name = $\"{p.name}!\" }\n"
             "let first (p: Point): str =\n    match p.tags with\n    | tag :: _ -> tag\n    | [] -> p.name\n"
             "let a (n: i64): str =\n    let p = make n\n    let q = rename p\n    $\"{p.name} {q.name} "
             "{q.x} {first q}\"\n"
             "let which (p: Point): i64 =\n    match p with\n    | { x = 1; name = _; tags = _ } -> 10\n    "
             "| { tags = _ :: rest; x = x; name = _ } -> x\n    | _ -> 0\n"
             "println (a 4)\nprintln (which (make 1))\nprintln (which (make 2))\n"),
        with(
            "",
            "type Point = { x: i64; y: f64; z: bool }\nlet p (n: i64): Point = { x = n; y = 1.5; z = n > 2 "
            "}\n"
            "let f (n: i64): i64 = if (p n).z then (p n).x else 0 - (p n).x\nprintln (f 1)\nprintln (f 3)\n"),
        with("",
             "let find (n: i64): option<str> = if n > 2 then Some $\"n{n}\" else None\n"
             "let show (found: option<str>): str =\n    match found with\n    | Some text -> text\n    | "
             "None -> \"none\"\n"
             "println (show (find 1))\nprintln (show (find 3))\n"),
        with(
            "",
            "let half (n: i64): result<i64, str> = if n % 2 == 0 then Ok (n / 2) else Error $\"{n} is odd\"\n"
            "let show (found: result<i64, str>): str =\n    match found with\n    | Ok number -> "
            "$\"{number}\"\n    | Error text -> text\n"
            "println (show (half 4))\nprintln (show (half 5))\n"),
        with(Trees, "println (total (build 6))\n"),
        with(Trees,
             "let rec grow (tree: Tree): Tree =\n    match tree with\n    | Leaf -> Node (Leaf, 1, Leaf)\n"
             "    | Node (l, v, r) -> Node (grow l, v + 1, grow r)\nlet t = build 4\nprintln (total (grow "
             "t))\nprintln (total t)\n"));
    CAPTURE(source);
    auto const expected = run(source, collected);
    auto const found = run(source, counted);
    CHECK_THAT(found.output, Catch::Matchers::Equals(expected.output));
    CHECK_THAT(found.output, !Catch::Matchers::StartsWith("not supported yet"));
    // Only the program itself keeps something: its top-level values.
    CHECK((found.left == 0 || source.contains("\nlet t = ") || source.contains("let mut t = ")
           || source.contains("let number = lazy")));
}

// Only if it is asked for by its name, in a release build on a quiet machine.
TEST_CASE("Counted.speed", "[.speed]")
{
    auto const [name, source] = GENERATE_COPY(table<std::string, std::string>({
        { "map",
          with(
              Lists,
              "let go (times: i64): i64 =\n    let mut xs = numbers 1000000\n"
              "    for i in 1 .. times do xs <- mapOnto [] (fun (x: i64) -> x + 1) xs\n    sumOnto 0 xs\n") },
        { "map_shared",
          with(Lists,
               "let go (times: i64): i64 =\n    let xs = numbers 1000000\n    let mut sum = 0\n"
               "    for i in 1 .. times do\n        let ys = mapOnto [] (fun (x: i64) -> x + 1) xs\n"
               "        match ys with\n        | first :: _ -> sum <- sum + first\n        | [] -> ()\n    "
               "sum + sumOnto 0 xs\n") },
        { "filter",
          with(Lists,
               "let go (times: i64): i64 =\n    let xs = numbers 1000000\n    let mut sum = 0\n"
               "    for i in 1 .. times do\n        let ys = filterOnto [] (fun (x: i64) -> x % 2 == 0) xs\n"
               "        match ys with\n        | first :: _ -> sum <- sum + first\n        | [] -> ()\n    "
               "sum + sumOnto 0 xs\n") },
        { "map any",
          with(Generic,
               "let numbers (count: i64): list<i64> =\n    let mut xs: list<i64> = []\n"
               "    for i in 1 .. count do xs <- (count - i + 1) :: xs\n    xs\n"
               "let go (times: i64): i64 =\n    let mut xs = numbers 1000000\n"
               "    for i in 1 .. times do xs <- mapAll [] (fun (x: i64) -> x + 1) xs\n    sum xs\n") },
        { "filter any",
          with(Generic,
               "let numbers (count: i64): list<i64> =\n    let mut xs: list<i64> = []\n"
               "    for i in 1 .. count do xs <- (count - i + 1) :: xs\n    xs\n"
               "let go (times: i64): i64 =\n    let xs = numbers 1000000\n    let mut sum = 0\n"
               "    for i in 1 .. times do\n        let ys = filterAll [] (fun (x: i64) -> x % 2 == 0) xs\n"
               "        match ys with\n        | first :: _ -> sum <- sum + first\n        | [] -> ()\n    "
               "sum\n") },
        { "map keeps",
          with(Generic,
               "let numbers (count: i64): list<i64> =\n    let mut xs: list<i64> = []\n"
               "    for i in 1 .. count do xs <- (count - i + 1) :: xs\n    xs\n"
               "let go (times: i64): i64 =\n    let mut xs = numbers 1000000\n"
               "    for i in 1 .. times do xs <- mapAll [] (fun (x: i64) -> x + times) xs\n    sum xs\n") },
        { "List.map",
          with("let numbers (count: i64): list<i64> =\n    let mut xs: list<i64> = []\n    for i in 1 .. "
               "count do xs <- (count - i + 1) :: xs\n    xs\n",
               "let go (times: i64): i64 =\n    let mut xs = numbers 1000000\n    for i in 1 .. times do xs "
               "<- map (fun x -> x + 1) xs\n    length xs\n") },
        { "List.filter",
          with("let numbers (count: i64): list<i64> =\n    let mut xs: list<i64> = []\n    for i in 1 .. "
               "count do xs <- (count - i + 1) :: xs\n    xs\n",
               "let go (times: i64): i64 =\n    let xs = numbers 1000000\n    let mut sum = 0\n    for i in "
               "1 .. times do sum <- sum + length (filter (fun x -> x % 2 == 0) xs)\n    sum\n") },
        { "List.sort",
          with("let numbers (count: i64): list<i64> =\n    let mut xs: list<i64> = []\n    for i in 1 .. "
               "count do xs <- (count - i + 1) :: xs\n    xs\n",
               "let go (times: i64): i64 =\n    let xs = map (fun x -> x * 7919 % 100003) (numbers 100000)\n "
               "   let mut sum = 0\n    for i in 1 .. times do sum <- sum + length (sort xs)\n    sum\n") },
        { "List.groupBy",
          with("let numbers (count: i64): list<i64> =\n    let mut xs: list<i64> = []\n    for i in 1 .. "
               "count do xs <- (count - i + 1) :: xs\n    xs\n",
               "let go (times: i64): i64 =\n    let xs = map (fun x -> $\"k{x % 20}\") (numbers 20000)\n    "
               "let mut sum = 0\n    for i in 1 .. times do sum <- sum + length (groupBy (fun x -> x) xs)\n  "
               "  sum\n") },
        { "texts",
          with(Texts,
               "let go (times: i64): i64 =\n    let mut sum = 0\n"
               "    for i in 1 .. times do sum <- sum + lengthOf 0 (names [] 300000)\n    sum\n") },
        { "tree",
          with(Trees,
               "let go (times: i64): i64 =\n    let mut sum = 0\n"
               "    for i in 1 .. times do sum <- sum + total (build 17)\n    sum\n") },
    }));
    auto const time = [&](Compile compile) {
        auto const once = [&](int times) {
            auto times5 = std::vector<double> {};
            for ([[maybe_unused]] auto const each: std::views::iota(0, 5))
                times5.push_back(run(source + std::format("println (go {})\n", times), compile).milliseconds);
            std::ranges::nth_element(times5, times5.begin() + 2);
            return times5[2];
        };
        return (once(12) - once(2)) / 10;
    };
    auto const old = time(collected);
    auto const now = time(counted);
    WARN(std::format("{:11} collected {:7.2f} ms   counted {:7.2f} ms   {:.2f}", name, old, now, now / old));
}
