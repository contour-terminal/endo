// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/catalogue/LibraryFile.hpp>
#include <frontend/check/TestInference.hpp>
#include <frontend/check/TestLimits.hpp>
#include <frontend/check/TestLowering.hpp>
#include <frontend/syntax/TestCorpus.hpp>
#include <typedtree/TestTree.hpp>

using namespace endo;
using namespace endo::frontend;
using namespace endo::frontend::testing;

namespace
{

constexpr auto NotSupportedYet = std::string_view { "not supported yet" };

/// An expression, what its names are, and the marks of its node.
struct MarkSample
{
    std::string_view source;
    std::string_view marks; ///< As in `overflow index`; empty for none.
};

/// @return The kinds of all marks of a source, in their order.
[[nodiscard]] std::string marksOf(std::string_view source)
{
    auto const result = lowered(source);
    if (!result.tree)
        return messages(result.diagnostics);
    auto mistakes = mistakesOf(*result.tree);
    if (!mistakes.empty())
        return mistakes;
    // Those of the text, since only there they are in order.
    auto const read = typedtree::fromText(typedtree::toText(*result.tree));
    auto text = std::string {};
    auto marks = std::vector<std::pair<uint32_t, std::string>> {};
    auto const written = typedtree::toText(*read);
    for (auto place = written.find("(marks ("); place != std::string::npos;
         place = written.find("(marks (", place + 1))
    {
        auto const end = written.find("))", place);
        for (auto const each: std::string_view { written }.substr(place + 7, end - place - 6)
                                  | std::views::split(std::string_view { ") (" }))
        {
            auto const one = std::string_view { each };
            auto const start = one.find(' ') + 1;
            text += (text.empty() ? "" : " ") + std::string { one.substr(start, one.find(')') - start) };
        }
    }
    return text;
}

/// @return The source with only the definitions of some functions, each at its old place.
[[nodiscard]] std::string onlyFunctions(std::string_view source, std::vector<std::string_view> const& names)
{
    auto result = std::string {};
    auto isKept = false;
    for (auto const part: source | std::views::split('\n'))
    {
        auto const line = std::string_view { part };
        if (!line.empty() && line.front() != ' ')
            isKept = std::ranges::any_of(names, [&](std::string_view name) {
                return line.contains(std::format(" {} ", name)) && line.contains('=');
            });
        if (isKept)
            result += line;
        result += '\n';
    }
    return result;
}

/// @return A function in the text of a tree with its places, but without the numbers of types, locals,
///         bindings and marks; these depend on the rest of the file.
[[nodiscard]] std::string functionIn(std::string_view tree, std::string_view name)
{
    auto const title = tree.find(std::format("\"{}\"", name), tree.find("\n  (function"));
    auto const start = tree.rfind("\n  (", title);
    auto end = tree.find("\n  (", start + 1);
    auto result = std::string {};
    auto isPlace = false;
    for (auto const character: tree.substr(start, end - start))
    {
        if (character == '@' || character == ' ')
            isPlace = character == '@';
        if (isPlace || character < '0' || character > '9')
            result += character;
    }
    return result;
}

} // namespace

TEST_CASE("Lowering: functions of larger files of the documentation")
{
    struct Row
    {
        std::string_view file;
        std::vector<std::string_view> functions;
    };

    auto const folder = std::filesystem::path { ENDO_TYPED_TREES_DIR };
    for (auto const& [file, functions]: std::vector<Row> {
             { .file = "loops", .functions = { "countdown", "total", "parity", "adder" } },
             { .file = "shapes", .functions = { "same", "swap", "isOdd", "small", "bit" } },
         })
    {
        auto const source = syntax::testing::readFile(folder / std::format("{}.endo", file));
        auto const expected = syntax::testing::readFile(folder / std::format("{}.tree", file));
        auto kept = functions;
        kept.emplace_back("limit"); // `countdown` uses it.
        auto const tree = treeOf(onlyFunctions(source, kept));
        for (auto const function: functions)
        {
            CAPTURE(file, function);
            CHECK(functionIn(tree, function) == functionIn(expected, function));
        }
    }
}

TEST_CASE("Lowering: the trees of the documentation")
{
    auto const folder = std::filesystem::path { ENDO_TYPED_TREES_DIR };
    auto const read = [&](std::string_view name, std::string_view extension) {
        return syntax::testing::readFile(folder / std::format("{}.{}", name, extension));
    };
    auto const geometry = read("Geometry", "endo");
    CHECK(treeOf(geometry, "Geometry.endo", typedtree::FileKind::Module) == read("Geometry", "tree"));
    auto const modules = exportsOf({ { .name = "Geometry", .source = geometry } });
    for (auto const name: std::to_array<std::string_view>({ "inc", "gcd", "fizzbuzz" }))
    {
        CAPTURE(name);
        auto const file = std::format("{}.endo", name);
        CHECK(treeOf(read(name, "endo"), file, typedtree::FileKind::Script, modules) == read(name, "tree"));
    }

    auto const replaced = [](std::string text, std::string_view old, std::string_view with) {
        auto const place = text.find(old);
        REQUIRE(place != std::string::npos);
        return text.replace(place, old.size(), with);
    };

    // Its source was written when 'File.readLine' gave an option.
    auto files = embeddedLibraryFiles();
    auto const natives = std::ranges::find(files, "Natives.endoi", &LibraryFile::name);
    REQUIRE(natives != files.end());
    natives->content =
        replaced(natives->content, "FileHandle -> result<option<str>, str>", "FileHandle -> option<str>");
    auto const catalogue = Catalogue::load(files);
    REQUIRE(catalogue);
    CHECK(treeOf(read("cleanup", "endo"), "cleanup.endo", typedtree::FileKind::Script, {}, *catalogue)
          == read("cleanup", "tree"));

    // This one has a pattern that leaves out a field without saying so, which the language does not allow.
    // With a `_` in the same space, one name stands one column further left.
    CHECK(treeOf(replaced(read("shapes", "endo"), "{ x = px }", "{x = px;_}"),
                 "shapes.endo",
                 typedtree::FileKind::Script,
                 modules)
          == replaced(read("shapes", "tree"), "@28:14-28:16", "@28:13-28:15"));
}

TEST_CASE("Lowering: the marks of each operation")
{
    auto const samples = std::to_array<MarkSample>({
        { .source = "let f (a: i64) (b: i64) = a / b", .marks = "overflow divisionByZero" },
        { .source = "let f (a: u8) (b: u8) = a / b", .marks = "divisionByZero" },
        { .source = "let f (a: bigint) (b: bigint) = a / b", .marks = "divisionByZero" },
        { .source = "let f (a: i64) (b: i64) = a % b", .marks = "divisionByZero" },
        { .source = "let f (a: f64) (b: f64) = a / b", .marks = "" },
        { .source = "let f (a: f64) (b: f64) = a + b * a - b", .marks = "" },
        { .source = "let f (a: i32) (b: i32) = a + b", .marks = "overflow" },
        { .source = "let f (a: bigint) (b: bigint) = a + b", .marks = "" },
        { .source = "let f (xs: list<str>) i = xs[i]", .marks = "index" },
        { .source = "let f (x: i64) = u8 x", .marks = "narrowing" },
        { .source = "let f (x: u8) = i64 x", .marks = "" },
        { .source = "let f (x: i64) = f64 x", .marks = "" },
        { .source = "let f (x: i64) (y: i64) = x ** y", .marks = "overflow negativeExponent" },
        { .source = "let f (x: i64) (n: i64) = shiftLeft x n", .marks = "shiftAmount" },
        { .source = "let f (x: i64) = -x", .marks = "overflow" },
        { .source = "let f (x: i64): i64 = unreachable", .marks = "unreachable" },
        { .source = "let f (x: i64) = -x + x / 2", .marks = "overflow overflow overflow divisionByZero" },
    });
    for (auto const& sample: samples)
    {
        CAPTURE(sample.source);
        CHECK(marksOf(sample.source) == sample.marks);
    }
}

TEST_CASE("Lowering: literals")
{
    checkSamples({
        { .source = "let x = 0x2A", .parts = { "(int 42)" } },
        { .source = "let x = 0b101", .parts = { "(int 5)" } },
        { .source = "let x = -7", .parts = { "(int -7)" } },
        { .source = "let x: bigint = 0xFFFFFFFFFFFFFFFFFFFF",
          .parts = { "(int 1208925819614629174706175)" } },
        { .source = "let x: bigint = -00123456789012345678901234567890",
          .parts = { "(int -123456789012345678901234567890)" } },
        { .source = "let x = 1.5", .parts = { "(float 1.5)" } },
        { .source = "let x: f32 = 0.1", .parts = { "(float 0.1)" } },
        { .source = "let x = 1e400000000 > 1.0", .parts = {} },
        { .source = "let x = true", .parts = { "(bool true)" } },
        { .source = "let x = ()", .parts = { "(unit)" } },
        { .source = R"(let x = "a\n")", .parts = { R"((string "a\n"))" } },
        { .source = "let x = 5MB",
          .parts = { R"((callDirect (builtin "Size.fromBytes") (typeArgs) (int 5242880)))" } },
        { .source = "let x = 1.5h",
          .parts = { R"((callDirect (builtin "TimeSpan.fromMilliseconds") (typeArgs) (int 5400000)))" } },
    });
}

TEST_CASE("Lowering: strings, lists, tuples and ranges")
{
    checkSamples({
        { .source = R"(let f (n: i64) (s: str) = $"{n} {s}")",
          .parts = { R"((callDirect (builtin "concat") tail (typeArgs) (callDirect (builtin "concat") )"
                     R"((typeArgs) (callDirect (builtin "toText") (typeArgs 0) (local 0)) (string " ")) )"
                     "(local 1))" } },
        { .source = R"(let x = $"")", .parts = { R"((string ""))" } },
        { .source = R"(let f (s: str) = $"{s}")", .parts = { "(notChecked) (local 0))" } },
        { .source = R"(let f a = a + "x")",
          .parts = { R"((callDirect (builtin "concat") tail (typeArgs) (local 0) (string "x")))" } },
        { .source = "let x = [1; 2] @ [3]",
          .parts = { R"((callDirect (builtin "append") (typeArgs 0) (list (int 1) (int 2)) (list (int )"
                     "3)))" } },
        { .source = "let x = 1 :: [2]", .parts = { R"((case "::" (int 1) (list (int 2))))" } },
        { .source = "let x = [1..3]",
          .parts = { R"((callDirect (builtin "range") (typeArgs 0) (int 1) (int 3)))" } },
        { .source = "let x = [1..2..9]",
          .parts = { R"((callDirect (builtin "rangeStep") (typeArgs 0) (int 1) (int 2) (int 9)))" } },
        { .source = "let x = ['a'..'e']",
          .parts = { R"((callDirect (builtin "charRange") (typeArgs) (string "a") (string "e")))" } },
        { .source = R"(let x = (1, "a"))", .parts = { R"((tuple (int 1) (string "a")))" } },
        { .source = "let f (p: (i64, str)) = p.1",
          .parts = { R"((match (local 0) (arm (tuple (wildcard) (bind 1 "")) (local 1))))" } },
    });
}

TEST_CASE("Lowering: conditions and loops")
{
    checkSamples({
        { .source = "let f a b = a && b || !a",
          .parts = { "(or (and (local 0) (local 1)) (not (local 0)))" } },
        { .source = "for (a, b) in [(1, 2)] do println (a + b)",
          .parts = { R"((forList 0 "")", R"((match (local 0) (arm (tuple (bind 1 "a") (bind 2 "b")))" } },
        { .source = "for _ in 3..1 do println 1", .parts = { R"((forRange 0 "" (int 3) (int 1) (int 1))" } },
        { .source = "for c in 'a'..'c' do println c",
          .parts = { R"((forList 0 "c" (callDirect (builtin "charRange"))" } },
        { .source = "let f (n: i64) =\n    let mut i = n\n    while i > 0 do\n        i <- i - 1\n"
                    "        if i == 5 then continue\n        if i == 3 then break\n    i",
          .parts = { R"((let 1 "i" mutable (local 0)))",
                     "(while (compare gt (local 1) (int 0)) (block (cleanup) (assign (local 1)",
                     "(if (compare eq (local 1) (int 5)) (continue) (unit))",
                     "(if (compare eq (local 1) (int 3)) (break) (unit))" } },
        { .source = "let r = ref 1\nr.value <- r.value + 1\nr <- 3",
          .parts = { "(initTopLevel 0 (newRef (int 1)))",
                     "(writeRef (topLevel 0 (typeArgs)) (arith add (marks (0 overflow)) (readRef (topLevel 0",
                     "(writeRef (topLevel 0 (typeArgs)) (int 3))" } },
        { .source = "let mut n = 1\nn <- 2",
          .parts = { R"((value 0 "n" mutable)", "(assign (topLevel 0) (int 2))" } },
    });
}

TEST_CASE("Lowering: calls")
{
    checkSamples({
        { .source = "let add a b = a + b\nlet g xs = map (add 1) xs",
          .parts = { "(partial (topLevel 0) (typeArgs) (int 1))" } },
        { .source = "let h x = fun y -> x + y\nprintln (h 1 2)",
          .parts = { R"((function 0 "h" (type 2) (arity 1))",
                     R"((lambda (params (1 "y" 0)) (captures 0) (notChecked))",
                     "(callIndirect (callDirect (topLevel 0) (typeArgs) (int 1)) (int 2))" } },
        { .source = "let add a b = a + b\nlet apply f x = f x\nprintln (apply add 1 2)",
          .parts = { "(callIndirect tail (local 0) (local 1))", "(callIndirect (callDirect (topLevel 1)" } },
        { .source = "let x = map Size.fromKB [1]",
          .parts = { R"((callDirect (builtin "map") (typeArgs 3 0) (lambda (params (0 "" 3)) (captures) )"
                     R"((notChecked) (callDirect (builtin "Size.fromKB") tail (marks (0 overflow)) )"
                     "(typeArgs) "
                     "(local 0))) (list (int 1)))" } },
        { .source = "let f (n: i64) = map (shiftLeft n) [1]",
          .parts = { R"((lambda (params (1 "" 0)) (captures 0) (notChecked) (callDirect (builtin )"
                     R"("shiftLeft") tail (marks (0 shiftAmount)) (typeArgs 0) (local 0) (local 1))))" } },
        { .source = "let f (n: i64) = map (shiftLeft (n + 1)) [1]",
          .parts = { R"((block (cleanup) (let 1 "" (arith add)", "(captures 1)" } },
        { .source = "let x = [1] |> map ref", .parts = { "(newRef (local 0))" } },
        { .source = "let x = map f64 [1]", .parts = { "(convert (local 0))" } },
        { .source = "let f (xs: list<i64>) = xs.length",
          .parts = { R"((callDirect (builtin "length") tail (typeArgs 0) (local 0)))" } },
        { .source = "let all ...xs = length xs\nprintln (all 1 2 3)",
          .parts = { "(callDirect (topLevel 0) (typeArgs 2) (list (int 1) (int 2) (int 3)))" } },
        { .source = "println args", .parts = { R"((builtin "args" (typeArgs)))" } },
    });
}

TEST_CASE("Lowering: pipes, composition and placeholders leave no trace")
{
    checkSamples({
        { .source = "let x = [1; 2] |> filter (_ > 1) |> map (fun n -> n + 1)",
          .parts = { R"((initTopLevel 0 (callDirect (builtin "map"))",
                     R"((callDirect (builtin "filter") (typeArgs 0) (lambda (params (1 "" 0)))" } },
        { .source = "let inc x = x + 1\nlet dec x = x - 1\nlet both = inc >> dec >> inc",
          .parts = { R"((lambda (params (0 "" 0)) (captures) (notChecked) (callDirect (topLevel 0) tail )"
                     "(typeArgs) (callDirect (topLevel 1) (typeArgs) (callDirect (topLevel 0) (typeArgs) "
                     "(local 0)))))" } },
        { .source = "let inc x = x + 1\nlet dec x = x - 1\nlet both = inc << dec",
          .parts = { "(callDirect (topLevel 0) tail (typeArgs) (callDirect (topLevel 1) (typeArgs) (local "
                     "0)))" } },
        { .source = "5 |> println", .parts = { R"((callDirect (builtin "println") (typeArgs 1) (int 5)))" } },
        // What stands in front is computed first.
        { .source = "let a () = 1\nlet b () = 2\nlet add x y = x + y\nprintln (a () |> add (b ()))",
          .parts = { R"((block (cleanup) (let 0 "" (callDirect (topLevel 0) (typeArgs) (unit))) (callDirect )"
                     "(topLevel 2) (typeArgs) (callDirect (topLevel 1) (typeArgs) (unit)) (local 0)))" } },
    });
}

TEST_CASE("Lowering: functions inside functions")
{
    checkSamples({
        { .source = "let f (n: i64) =\n    let rec loop i = if i == 0 then n else loop (i - 1)\n    loop n",
          .parts = { R"((letRec (rec 1 "loop" (lambda (params (2 "i" 0)) (captures 0 1) (notChecked))",
                     "(callIndirect tail (local 1) (arith sub",
                     "(callIndirect tail (local 1) (local 0))" } },
        // A generic one is there once for each type.
        { .source = "let f (n: i64) =\n    let pair x = (x, x)\n    let a = pair n\n    let b = pair \"s\"\n"
                    "    let c = pair 3\n    (a, b, c)",
          .parts = { R"((let 1 "pair" (lambda (params (2 "x" 0)) (captures) (notChecked) (tuple (local 2) )"
                     R"((local 2)))) (let 3 "pair" (lambda (params (4 "x")",
                     R"((let 5 "a" (callIndirect (local 1) (local 0))))",
                     R"((let 6 "b" (callIndirect (local 3) (string "s"))))",
                     R"((let 7 "c" (callIndirect (local 1) (int 3))))" } },
        { .source = "let f (n: i64) =\n    let same x = x\n    let twice x = (same x, same [x])\n"
                    R"(    (twice n, twice "s"))",
          .parts = { R"("same")", "(captures 1 3)" } },
        { .source = "let f (n: i64) =\n    let unused x = x\n    n", .parts = { "(notChecked) (local 0))" } },
        { .source = "let f (x: 'a) =\n    let pair y = (x, y)\n    (pair 1, pair x)",
          .parts = { "(generics ())", R"((let 1 "pair")", R"((let 3 "pair")" } },
        { .source = "let f (n: i64) =\n    let rec even k = if k == 0 then true else odd (k - 1)\n"
                    "    and odd k = if k == 0 then false else even (k - 1)\n    even n",
          .parts = { "(captures 3)", "(captures 1)" } },
        { .source = "let f (p: (i64, i64)) =\n    let (a, b) = p\n    a * b",
          .parts = { R"((let 1 "" (local 0)))",
                     R"((let 2 "a" (match (local 1) (arm (tuple (bind 3 "a") (wildcard)) (local 3)))))" } },
        { .source = "let f (a, b) c = a + b + c",
          .parts = { R"((params (0 "" 1) (1 "c" 0)))",
                     R"((match (local 0) (arm (tuple (bind 2 "a") (bind 3 "b")))" } },
    });
}

TEST_CASE("Lowering: tail calls")
{
    checkSamples({
        { .source = "let rec loop (n: i64): i64 = if n == 0 then 0 else loop (n - 1)",
          .parts = { "(callDirect (topLevel 0) tail (typeArgs) (arith sub" } },
        { .source = "let rec loop (n: i64): i64 = if n == 0 then 0 else 1 + loop (n - 1)",
          .parts = { "(callDirect (topLevel 0) (typeArgs) (arith sub" } },
        { .source = "let rec all (n: i64): bool = n == 0 || all (n - 1)",
          .parts = { "(callDirect (topLevel 0)" } },
        { .source = "let f x =\n    println x\n    println x",
          .parts = { R"((callDirect (builtin "println") (typeArgs 0) (local 0)) (callDirect (builtin )"
                     R"("println") tail)" } },
    });
}

TEST_CASE("Lowering: the top level")
{
    checkSamples({
        { .source = "println \"a\"\nlet x = ps ()\nprintln x",
          .parts = { R"((string "a")) (initTopLevel 0 (callDirect (builtin "ps") (typeArgs) (unit))) )"
                     R"((callDirect (builtin "println"))" } },
        { .source = "let rec f (n: i64): i64 = if n < 1 then 0 else g (n - 1)\nand g (n: i64): i64 = f n",
          .parts = { R"((function 0 "f")", "(group 0)", "(callDirect (topLevel 1)", R"((function 1 "g")" } },
        { .source = "let same a b = a == b\nlet less a b = a < b && same a b\nprintln (same 1 2)",
          .parts = { "(generics (comparable))",
                     "(generics (ordered))",
                     "(callDirect (topLevel 0) (typeArgs 5)" } },
        { .source = "module Inner =\n    let private x = 1\n    let y = x + 1\nprintln Inner.y",
          .parts = { R"((value 0 "Inner.x" private)", R"((value 1 "Inner.y")" } },
        { .source = "let (a, b) = (1, 2)\nprintln (a + b)",
          .parts = { R"((match (tuple (int 1) (int 2)) (arm (tuple (bind 0 "a") (bind 1 "b")) (block )"
                     "(cleanup) (initTopLevel 0 (local 0)) (initTopLevel 1 (local 1)))))" } },
        { .source = "let f = fun x y -> x + y + 1", .parts = { R"((function 0 "f" (type 2) (arity 2))" } },
        { .source = "let f (x: i64)\n    requires x > 0\n    ensures result > 0\n  = x",
          .parts = { R"((notChecked "requires" "ensures"))" } },
        { .source = "let f (x: i64) =\n    assert x > 0\n    x",
          .parts = { R"((notChecked "assert") (local 0))" } },
        { .source = R"(assume 1 > 0 because "so")",
          .parts = { R"((main (notChecked "assume") (cleanup)))" } },
        { .source = "let f (x: i64 where self > 0) = x", .parts = { R"((notChecked "where"))" } },
        { .source = "let f () uses net = 1", .parts = { "(notChecked)" } },
    });
}

TEST_CASE("Lowering: less usual programs have valid trees")
{
    auto const sources = std::to_array<std::string_view>({
        "let f (o: option<i64>) (g: i64 -> option<i64>) = o.bind g",
        "let f (o: option<i64>): (i64 -> option<i64>) -> option<i64> = o.bind",
        "let f (n: i64) (o: option<i64>) (g: i64 -> i64 -> option<i64>) = o.bind (g (n + 1))",
        "let all (a: i64) ...xs = a + sum xs\nlet g = all\nprintln (all 1)\nprintln (all 1 2 3)",
        "let f (n: i64) =\n    let count ...xs = n + length xs\n    count 1 2 + count \"a\"",
        "let pick (n: i64) = fun (x: i64) -> x + n\nlet g = pick 1 >> pick 2 << pick 3\nprintln (g 1)",
        "let f (n: i64) = (fun x -> x + n) >> (_ * n)",
        "let f (g: i64 -> i64) (n: i64) = n |> (g >> g) |> g",
        "let pick (n: i64) = fun (x: i64) -> x + n\nprintln (5 |> pick 1)\nprintln (pick 2 |> (fun g -> g "
        "1))",
        "let _ = 5\nlet () = println 1\nlet f () =\n    let _ = 6\n    let () = println 2\n    ()\nf ()",
        "let f (p: ((i64, str), bool)) =\n    let ((a, _), c) = p\n    (a, c)",
        "let ((a, b), _) = ((1, 2), 3)\nlet f x = a + b + x",
        R"(let export NAME = "x")",
        "for ((a, b), c) in [((1, 2), 3)] do println (a + b + c)",
        "for i in (1..3) do println i",
        "let f (n: i64) =\n    let rec a x = if n > 0 then b [x] else 0\n    and b (y: list<i64>) = length "
        "y\n    a n",
        "let f (n: i64) =\n    let rec a x (y: i64) = if y > 0 then a x (y - 1) else x\n    (a n 1, a \"s\" "
        "2)",
        "let f (n: i64) =\n    let outer x =\n        let inner y = (x, y)\n        (inner 1, inner \"a\")\n"
        "    (outer n, outer true)",
        "let f (n: i64) =\n    let empty = []\n    (n :: empty, \"a\" :: empty)",
        "let f (n: i64) =\n    let same x = x\n    let g = fun () -> same n\n    g ()",
        "let f (xs: list<i64>) = xs |> map (fun x -> xs |> map (fun y -> x + y))",
        "let f (x: 'a) (g: 'a -> 'b) = [x] |> map g",
        "let g: str -> unit = println\nlet x = map toText [1]",
        "let f (n: i64) = let a = n in let b = a + 1 in a * b",
        "let f n = { println n; println n }",
        "let f (n: i64) =\n    if n > 1 then println 1\n    elif n > 0 then println 2\n    println 3",
        "type Port = i64 where self > 0\nlet p = Port 80\nlet ps = map Port [1; 2]",
        "let f (n: i64): i64 =\n    while true do\n        let a = n\n    n",
        "let f (n: i64) =\n    for i in 1..n do\n        assert i > 0",
        "let f (t: (i64, (str, bool))) = t.snd.fst",
        R"(println $"{1 + 2} and {[1; 2]}{(1, true)}")",
        "let f (x: 'a) =\n    let g (y: 'a) = [x; y]\n    g x",
    });
    for (auto const source: sources)
    {
        CAPTURE(source);
        auto const result = lowered(source);
        auto const reported = messages(result.diagnostics);
        CAPTURE(reported);
        CHECK(reported.empty());
        if (result.tree)
            CHECK(mistakesOf(*result.tree).empty());
    }
}

TEST_CASE("Lowering: what is not supported yet is reported once")
{
    auto const samples = std::to_array<std::string_view>({
        "let port = tryPort 1\ntype Port = i64 where self > 0\nlet a = tryPort 1\nlet b = tryPort 2",
        "let xs = lazy 1\nlet ys = lazy 2",
    });
    for (auto const source: samples)
    {
        CAPTURE(source);
        auto const result = lowered(source);
        CHECK(result.isChecked);
        CHECK(!result.tree);
        REQUIRE(!result.diagnostics.empty());
        auto seen = std::vector<std::string> {};
        for (auto const& diagnostic: result.diagnostics)
        {
            CHECK(diagnostic.message.starts_with(NotSupportedYet));
            CHECK(!std::ranges::contains(seen, diagnostic.message));
            seen.push_back(diagnostic.message);
        }
    }
}

TEST_CASE("Lowering: the trees of the corpus are valid")
{
    auto complete = std::size_t { 0 };
    for (auto const& program: syntax::testing::corpus(ENDO_STRICT_TESTS_DIR))
    {
        if (program.source.contains("# expect-error:") || program.source.contains("# expect-parse-error:"))
            continue;
        auto const result = lowered(program.source);
        if (!result.isChecked)
            continue;
        CAPTURE(program.name);
        if (result.tree)
        {
            CHECK(mistakesOf(*result.tree).empty());
            CHECK(result.diagnostics.empty());
            ++complete;
            continue;
        }
        for (auto const& diagnostic: result.diagnostics)
            CHECK(diagnostic.message.starts_with(NotSupportedYet));
    }
    CAPTURE(complete);
    CHECK(complete > 140);
}

TEST_CASE("Lowering: long files and long lists")
{
    SECTION("a list with many elements is one node")
    {
        auto source = std::string { "let xs = [0" };
        for (auto const number: std::views::iota(1, 10'000))
            source += std::format("; {}", number);
        auto const shape = shapeOf(source + "]");
        CHECK(shape.contains("(list (int 0) (int 1)"));
        CHECK(shape.find("(list") == shape.rfind("(list"));
    }
    SECTION("the time grows with the size of the file")
    {
        auto const sourceOf = [](int count) {
            auto source = std::string { "let add a b = a + b\nlet work (n: i64) =\n" };
            for (auto const number: std::views::iota(0, count))
                source += std::format("    let same{0} x = x\n    let a{0} = same{0} n |> add 1\n", number);
            source += "    n\n";
            for (auto const number: std::views::iota(0, count))
                source +=
                    std::format("let f{0} x = if x > {0} then x else x + 1\nprintln (f{0} 1)\n", number);
            return source;
        };
        auto const timeFor = [&](int count) {
            auto const file = inferred(sourceOf(count));
            CHECK(messages(file.diagnostics).empty());
            return timeOf([&] {
                auto diagnostics = Diagnostics { "t.endo" };
                CHECK(lower(file.file, Catalogue::builtIn(), {}, diagnostics));
            });
        };
        constexpr auto Count = 1000;
        constexpr auto Factor = 4;
        auto const small = timeFor(Count);
        auto const large = timeFor(Count * Factor);
        CAPTURE(small, large);
        CHECK(large < small * Factor * 2.5);
    }
    SECTION("copies of generic functions do not grow without bound")
    {
        auto source = std::string { "let f (n: i64) =\n    let g0 x = x\n" };
        for (auto const number: std::views::iota(1, 40))
            source += std::format(
                "    let g{0} x =\n        let a = g{1} [x]\n        let b = g{1} (x, 1)\n        x\n",
                number,
                number - 1);
        source += "    g39 n\n";
        auto const result = lowered(source);
        CHECK(result.isChecked);
        CHECK(messages(result.diagnostics).contains("copies of a generic function"));
    }
    SECTION("the deepest expression")
    {
        auto const source = std::format("let x = {}1{}", std::string(200, '('), std::string(200, ')'));
        CHECK(shapeOf(source).contains("(initTopLevel 0 (int 1))"));
    }
}

/// Writes the tree of every program of tests-strict/ that has one, with what it prints, into the folder that
/// the environment variable ENDO_WRITE_TREES_TO names. Put into tests-trees/, test-endo-codegen runs them.
TEST_CASE("Lowering: write the trees of the corpus", "[.][write-trees]")
{
    auto const* const folder = std::getenv("ENDO_WRITE_TREES_TO");
    if (folder == nullptr)
        SKIP("ENDO_WRITE_TREES_TO is not set");
    for (auto const& program: syntax::testing::corpus(ENDO_STRICT_TESTS_DIR))
    {
        if (program.source.contains("# expect-") || program.source.contains("# skip:"))
            continue;
        auto const result =
            lowered(program.source, std::filesystem::path { program.name }.filename().string());
        if (!result.tree)
            continue;
        auto text = std::string {};
        for (auto const& line: syntax::testing::valuesOf(program, "# expect:"))
            text += std::format("; expect: {}\n", line);
        auto name = "corpus-" + program.name.substr(0, program.name.rfind('.'));
        std::ranges::replace(name, '/', '-');
        auto file = std::ofstream { std::filesystem::path { folder } / (name + ".tree"), std::ios::binary };
        file << text << typedtree::toText(*result.tree);
        CHECK(file.good());
    }
}

TEST_CASE("Lowering: a wrong tree is an error and not the end of the program")
{
    using namespace typedtree;
    auto t = typedtree::test::TestTree {};
    auto const sum = [&](ExprId left, ExprId right) {
        return t.add(ArithExpr { ArithOp::Add }, t.i64, { left, right }, { MarkKind::Overflow });
    };
    auto const part = sum(t.integer("1"), t.integer("2"));

    SECTION("an expression with a mark is used twice")
    {
        t.tree.setMain({ .statements = { t.block({ t.let(0, sum(part, part)), t.nothing() }) },
                         .notChecked = {},
                         .cleanup = {} });
        auto diagnostics = Diagnostics { "t.endo" };
        CHECK(!finishTree(std::move(t.tree), diagnostics));
        REQUIRE(diagnostics.all().size() == 1);
        auto const& error = diagnostics.all().front();
        CHECK(error.severity == Severity::Error);
        CHECK(error.message.starts_with("internal error: the typed tree is wrong: expression "));
        CHECK(error.cause == DiagnosticCause::Program);
    }
    SECTION("a correct one gets its numbers")
    {
        auto const whole = sum(part, t.integer("3"));
        t.tree.setMain(
            { .statements = { t.block({ t.let(0, whole), t.nothing() }) }, .notChecked = {}, .cleanup = {} });
        auto diagnostics = Diagnostics { "t.endo" };
        auto const tree = finishTree(std::move(t.tree), diagnostics);
        CAPTURE(messages({ diagnostics.all().begin(), diagnostics.all().end() }));
        CHECK(diagnostics.all().empty());
        REQUIRE(tree);
        CHECK(tree->expr(whole).marks == std::vector { MarkId { 0 } });
    }
}

TEST_CASE("Lowering: what is not supported yet is no mistake of the program")
{
    auto const result = lowered(sourceBeyondALimit());
    CHECK(result.isChecked);
    CHECK(!result.tree);
    REQUIRE(result.diagnostics.size() == 1);
    CHECK(result.diagnostics.front().cause == DiagnosticCause::NotSupported);
}
