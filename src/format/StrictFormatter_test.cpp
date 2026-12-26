// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <format/StrictFormatter.hpp>
#include <format/Verification.hpp>
#include <frontend/SourcePosition.hpp>
#include <frontend/check/ProcessorTime_testing.hpp>
#include <frontend/syntax/Parser.hpp>
#include <frontend/syntax/Printer.hpp>

using endo::format::formatStrict;
namespace frontend = endo::frontend;

namespace
{

/// @return The formatted text, or the messages.
[[nodiscard]] std::string formatted(std::string_view source)
{
    auto result = formatStrict(source, "test.endo");
    if (!result)
        return "ERROR " + result.error();
    INFO(result->faults);
    CHECK(result->faults.empty());
    return result->text;
}

/// A source and what it is formatted to.
class Sample
{
  public:
    Sample(std::string_view whatItShows, std::string_view written, std::string_view result):
        what { whatItShows }, source { written }, expected { result }
    {
    }

    std::string_view what;     ///< What it shows.
    std::string_view source;   ///< What is formatted.
    std::string_view expected; ///< What has to come out.
};

/// Checks samples, and that formatting what is expected changes nothing.
void check(std::initializer_list<Sample> samples)
{
    for (auto const& sample: samples)
    {
        INFO(sample.what);
        CHECK(formatted(sample.source) == sample.expected);
        CHECK(formatted(sample.expected) == sample.expected);
    }
}

} // namespace

TEST_CASE("StrictFormatter: definitions", "[format]")
{
    check({
        { "spaces", "let   x =  1+2*3\n", "let x = 1 + 2 * 3\n" },
        {
            "parameters",
            "let add  (x:i64)  (y : i64) :i64 = x+y\n",
            "let add (x: i64) (y: i64): i64 = x + y\n",
        },
        { "modifiers", "let  private  rec f x = f x\n", "let private rec f x = f x\n" },
        { "block", "let f x =\n  let y = x\n  y\n", "let f x =\n    let y = x\n    y\n" },
        { "and", "let rec a x = b x\nand b x = a x\n", "let rec a x = b x\nand b x = a x\n" },
    });
}

TEST_CASE("StrictFormatter: clauses", "[format]")
{
    check({
        {
            "clauses",
            "let f (x: i64): i64 uses console requires x > 0 ensures result > 0 = x\n",
            "let f (x: i64): i64\n    uses console\n    requires x > 0\n    ensures result > 0\n  = x\n",
        },
        {
            "loop",
            "while y > 0 do\n  invariant y >= 0\n  decreases y\n  y <- y - 1\n",
            "while y > 0 do\n    invariant y >= 0\n    decreases y\n    y <- y - 1\n",
        },
        {
            "assume",
            "assert x>0\nassume x>1 because \"so\"\n",
            "assert x > 0\nassume x > 1 because \"so\"\n",
        },
    });
}

TEST_CASE("StrictFormatter: expressions", "[format]")
{
    check({
        {
            "if",
            "let f x = if x > 0 then \"a\" else \"b\"\n",
            "let f x =\n    if x > 0 then \"a\"\n    else \"b\"\n",
        },
        {
            "elif",
            "let f x = if x > 0 then 1 elif x == 0 then 2 else 3\n",
            "let f x =\n    if x > 0 then\n        1\n    elif x == 0 then 2\n    else 3\n",
        },
        {
            "match",
            "let f x = match x with | 0 -> \"zero\" | _ -> \"other\"\n",
            "let f x =\n    match x with\n    | 0 -> \"zero\"\n    | _ -> \"other\"\n",
        },
        { "lambda", "let g = xs |> map (fun x->x*2)\n", "let g = xs |> map (fun x -> x * 2)\n" },
        { "placeholder", "let g = xs |> filter (_ != \"\")\n", "let g = xs |> filter (_ != \"\")\n" },
        {
            "records",
            "type P = {name:str;age:i64}\nlet p = {name = \"a\";age = 1}\nlet q = {p with age = 2}\n",
            "type P = { name: str; age: i64 }\nlet p = { name = \"a\"; age = 1 }\nlet q = { p with age = 2 "
            "}\n",
        },
        { "marked type", "gc   type N = {a:i64}\n", "gc type N = { a: i64 }\n" },
        { "owned type",
          "own  type N   closed  by  N.close = {mut  a:i64;b:str}\n",
          "own type N closed by N.close = { mut a: i64; b: str }\n" },
        { "passing",
          "let f (a:own  T) (b:mut T) (g:own T->(n:mut i64)->unit) = f (mut  a.b[1]) b\n",
          "let f (a: own T) (b: mut T) (g: own T -> (n: mut i64) -> unit) = f (mut a.b[1]) b\n" },
        { "union", "type S =\n  | C of radius:i64\n  | E\n", "type S =\n    | C of radius: i64\n    | E\n" },
        { "try", "try\n  f ()\nfinally\n  g ()\n", "try\n    f ()\nfinally\n    g ()\n" },
    });
}

TEST_CASE("StrictFormatter: commands", "[format]")
{
    check({
        { "words", "&   git   log  --oneline |  head -n 5\n", "& git log --oneline | head -n 5\n" },
        { "value", "let x = (&  ls -la)\n", "let x = (& ls -la)\n" },
        { "environment", "&{A = \"1\";B = \"2\"} env\n", "& { A = \"1\"; B = \"2\" } env\n" },
        { "redirects", "& a  > out 2>&1  b\n", "& a > out 2>&1 b\n" },
    });
}

TEST_CASE("StrictFormatter: declarations", "[format]")
{
    check({
        { "uses line", "uses   console,fs.read\n\nprintln 1\n", "uses console, fs.read\n\nprintln 1\n" },
        {
            "proof line",
            "uses   console\n# why\nrequires    proof   # all\nprintln 1\n",
            "uses console\n# why\nrequires proof # all\nprintln 1\n",
        },
        {
            "line without a proof",
            "without    proof\nlet a = 1\n",
            "without proof\nlet a = 1\n",
        },
        {
            "modules",
            "import A\nopen B with (x,y)\nmodule M =\n  let a = 1\n",
            "import A\nopen B with (x, y)\n\nmodule M =\n    let a = 1\n",
        },
        {
            "types",
            "type Port = i64 where self>=1\ntype V<'a,'n:bigint> = list<'a> where length self == 'n\n",
            "type Port = i64 where self >= 1\ntype V<'a, 'n: bigint> = list<'a> where length self == 'n\n",
        },
        {
            "property",
            "let X with get () = a and set (v) = a <- v\n",
            "let X\n    with get () = a\n    and set (v) = a <- v\n",
        },
        {
            "function type",
            "let f (g: (i64->str uses net)) : unit = ()\n",
            "let f (g: i64 -> str uses net): unit = ()\n",
        },
        {
            "apart",
            "let a = 1\nlet f x =\n  let y = x\n  y\nlet b = 2\n",
            "let a = 1\n\nlet f x =\n    let y = x\n    y\n\nlet b = 2\n",
        },
        { "blank lines", "let a = 1\n\n\n\nlet b = 2\n", "let a = 1\n\nlet b = 2\n" },
    });
}

TEST_CASE("StrictFormatter: sequences and other constructs", "[format]")
{
    check({
        { "for", "for x in [1..10] do println x\n", "for x in [1..10] do\n    println x\n" },
        { "seq", "let s = seq { yield 1; yield! [2..3] }\n", "let s = seq { yield 1; yield! [2..3] }\n" },
        { "lazy", "let v = lazy (f   1)\n", "let v = lazy (f 1)\n" },
        {
            "comprehension",
            "let c = [for x in xs when x>0 -> x*x]\n",
            "let c = [for x in xs when x > 0 -> x * x]\n",
        },
        {
            "operators",
            "let a = (x ?| y,  !z,  -w,  u?,  r?.f,  xs[0],  h :: t @ [])\n",
            "let a = (x ?| y, !z, -w, u?, r?.f, xs[0], h :: t @ [])\n",
        },
        { "interpolation", "let s = $\"a {x+1}  b\"\n", "let s = $\"a {x+1}  b\"\n" },
        {
            "patterns",
            "match p with\n| Some (a,b) when a>0 -> a\n| 1 | 2 as n -> n\n| {x; _} -> x\n",
            "match p with\n| Some (a,b) when a > 0 -> a\n| 1 | 2 as n -> n\n| {x; _} -> x\n",
        },
    });
}

TEST_CASE("StrictFormatter: what does not fit is broken", "[format]")
{
    check({
        {
            "pipeline",
            "let result = [1; 2; 3] |> map (fun value -> value * 1000000) |> filter (fun value -> value > "
            "100) "
            "|> reverse |> length\n",
            "let result =\n"
            "    [1; 2; 3]\n"
            "        |> map (fun value -> value * 1000000)\n"
            "        |> filter (fun value -> value > 100)\n"
            "        |> reverse\n"
            "        |> length\n",
        },
        {
            "command",
            "& git log --oneline --decorate --graph --all --since=yesterday | grep --invert-match merge "
            "| head -n 25\n",
            "& git log --oneline --decorate --graph --all --since=yesterday\n"
            "    | grep --invert-match merge\n"
            "    | head -n 25\n",
        },
        {
            "list",
            "let names = [\"a rather long name\"; \"another rather long name\"; \"a third rather long "
            "name\"; "
            "\"a fourth one\"]\n",
            "let names = [\n"
            "    \"a rather long name\";\n"
            "    \"another rather long name\";\n"
            "    \"a third rather long name\";\n"
            "    \"a fourth one\"\n"
            "]\n",
        },
        {
            "lambda",
            "let hosts = names |> map (fun name -> match split \" \" name with | _ :: host :: _ -> host | _ "
            "-> "
            "\"\")\n",
            "let hosts =\n"
            "    names\n"
            "        |> map (fun name ->\n"
            "            match split \" \" name with\n"
            "            | _ :: host :: _ -> host\n"
            "            | _ -> \"\")\n",
        },
    });
}

TEST_CASE("StrictFormatter: an operator behind an if or a match", "[format]")
{
    check({
        {
            "behind an if, for all of it",
            "if a then\n    b\nelse\n    c\n|> f\n",
            "if a then b\nelse c\n|> f\n",
        },
        {
            "behind an if without else",
            "if a then\n    b\n|> f\n",
            "if a then b\n|> f\n",
        },
        {
            "behind an if in a block",
            "let g () =\n    if a then b\n    else c\n    |> f\n",
            "let g () =\n    if a then b\n    else c\n    |> f\n",
        },
        { "in the last branch", "if a then b\nelse c |> f\n", "if a then b\nelse c |> f\n" },
        {
            "behind a match, for all of it",
            "match x with\n| A -> 1\n| B -> 2\n|> f\n",
            "match x with\n| A -> 1\n| B -> 2\n|> f\n",
        },
        {
            "in the last arm",
            "match x with\n| A -> 1\n| B -> 2 |> f\n",
            "match x with\n| A -> 1\n| B -> 2 |> f\n",
        },
        {
            "in a definition",
            "let y =\n    match x with\n    | A -> 1\n    |> f\n",
            "let y =\n    match x with\n    | A -> 1\n    |> f\n",
        },
    });
}

TEST_CASE("StrictFormatter: a statement that would read differently stays and is reported", "[format]")
{
    auto const source = std::string { "let   a = 1\nlet   b = 2\nlet   c = 3\n" };
    auto diagnostics = frontend::Diagnostics { "test.endo" };
    auto const file = frontend::syntax::parse(source, "test.endo", diagnostics);
    // A formatter that gets the second statement wrong.
    auto const faulty = [](std::set<std::size_t> const& kept) {
        return std::string { "let a = 1\n" } + (kept.contains(1) ? "let   b = 2\n" : "let b = 5\n")
               + "let c = 3\n";
    };
    auto const result = endo::format::verified(source, "test.endo", file, faulty);
    REQUIRE(result.has_value());
    CHECK(result->text == "let a = 1\nlet   b = 2\nlet c = 3\n");
    CHECK(result->faults.starts_with("test.endo:2:"));
    CHECK(std::ranges::count(result->faults, '\n') == 1);

    // One that never gets it right leaves the file.
    auto const hopeless = [](std::set<std::size_t> const& /*kept*/) {
        return std::string { "let a = 1\n" };
    };
    CHECK(!endo::format::verified(source, "test.endo", file, hopeless).has_value());
}

TEST_CASE("StrictFormatter: comments stay", "[format]")
{
    check({
        { "own line", "# a\n\n# b\nlet x = 1\n", "# a\n\n# b\nlet x = 1\n" },
        { "behind", "let x = 1   # one\nlet y = 2 // two\n", "let x = 1 # one\nlet y = 2 // two\n" },
        { "in a list", "let x = [\n 1; # one\n 2 # two\n]\n", "let x = [\n    1; # one\n    2 # two\n]\n" },
        { "block comment", "(* a\n   b *)\nlet x = 1\n", "(* a\n   b *)\nlet x = 1\n" },
        { "before else", "if a then\n  b\n# why\nelse\n  c\n", "if a then b\n# why\nelse c\n" },
        {
            "off",
            "# endo format off\nlet   x = 1\n# endo format on\nlet   y = 2\n",
            "# endo format off\nlet   x = 1\n# endo format on\nlet y = 2\n",
        },
    });
}

TEST_CASE("StrictFormatter: what is switched off stays, also behind other comments", "[format]")
{
    check({
        {
            "behind a header",
            "# SPDX\n# endo format off\nlet   x = 1\n# endo format on\nlet   y = 2\n",
            "# SPDX\n# endo format off\nlet   x = 1\n# endo format on\nlet y = 2\n",
        },
        {
            "the uses line",
            "# endo format off\nuses   console\n# endo format on\nprintln   1\n",
            "# endo format off\nuses   console\n# endo format on\nprintln 1\n",
        },
        {
            "the proof line with the uses line",
            "# endo format off\nuses   console\nrequires   proof\n# endo format on\nprintln   1\n",
            "# endo format off\nuses   console\nrequires   proof\n# endo format on\nprintln 1\n",
        },
        {
            "a whole file",
            "# about\n\n# endo format off\nuses   console\nprintln   1\n",
            "# about\n\n# endo format off\nuses   console\nprintln   1\n",
        },
        {
            "in a block indented by two",
            "let f x =\n  # endo format off\n  let   y = x\n  # endo format on\n  y\n",
            "let f x =\n    # endo format off\n    let   y = x\n    # endo format on\n    y\n",
        },
        {
            "a string over two lines in such a block",
            "let f x =\n  # endo format off\n  let   y = \"a\n  b\"\n  # endo format on\n  y\n",
            "let f x =\n    # endo format off\n    let   y = \"a\n  b\"\n    # endo format on\n    y\n",
        },
        {
            "not switched on again in a block",
            "let f x =\n  # endo format off\n  let   y = x\n  y\nlet   z = 1\n",
            "let f x =\n    # endo format off\n    let   y = x\n    y\n\nlet   z = 1\n",
        },
    });
}

TEST_CASE("StrictFormatter: a comment stays between the same words", "[format]")
{
    check({
        {
            "last in a record",
            "let p = {\n  a = 1 # one\n  # last\n}\n",
            "let p = {\n    a = 1 # one\n    # last\n}\n",
        },
        {
            "last in a list",
            "let l = [\n  1\n  # last\n]\n",
            "let l = [\n    1\n    # last\n]\n",
        },
        {
            "last in a type",
            "type P = {\n  a: i64\n  # last\n}\n",
            "type P = {\n    a: i64\n    # last\n}\n",
        },
        {
            "behind the last thing in parentheses",
            "let x = (f 1 # one\n)\n",
            "let x =\n    (f 1 # one\n    )\n",
        },
        {
            "behind else",
            "if a then\n  b\nelse # why\n  c\n",
            "if a then b\nelse # why\n    c\n",
        },
        {
            "at the end of a block",
            "let f x =\n    x\n    # done\nlet y = 2\n",
            "let f x =\n    x\n    # done\n\nlet y = 2\n",
        },
    });
}

TEST_CASE("StrictFormatter: a long sum takes no longer than its length says", "[format]")
{
    auto const sum = [](int terms) {
        auto source = std::string { "let total = value0" };
        for (auto const term: std::views::iota(1, terms))
            source += " + value" + std::to_string(term);
        return source + "\n";
    };
    auto const secondsFor = [](std::string const& source) {
        return endo::frontend::testing::timeOf([&] { CHECK(formatStrict(source, "test.endo").has_value()); });
    };
    auto const little = secondsFor(sum(50));
    auto const much = secondsFor(sum(200));
    // Four times as long: about four times the time, and never the sixty-four of a cubic one.
    CHECK(much < (20 * little) + 0.5);
}

TEST_CASE("StrictFormatter: the time grows with the length, also with comments", "[format]")
{
    auto const definitions = [](int count) {
        auto source = std::string {};
        for (auto const index: std::views::iota(0, count))
            source += std::format("# about {0}\nlet value{0} = {0} + 1 # behind\n", index);
        return source;
    };
    auto const secondsFor = [](std::string const& source) {
        return endo::frontend::testing::timeOf([&] { CHECK(formatStrict(source, "test.endo").has_value()); });
    };
    auto const little = secondsFor(definitions(800));
    auto const much = secondsFor(definitions(3200));
    // Four times as long: about four times the time, and not the sixteen of a quadratic one.
    CHECK(much < (10 * little) + 0.5);
}

TEST_CASE("StrictFormatter: all statements that differ are kept at once", "[format]")
{
    auto source = std::string {};
    for (auto const index: std::views::iota(0, 200))
        source += std::format("let   v{} = 1\n", index);
    auto diagnostics = frontend::Diagnostics { "test.endo" };
    auto const file = frontend::syntax::parse(source, "test.endo", diagnostics);
    auto passes = 0;
    // A formatter that gets every statement wrong.
    auto const faulty = [&](std::set<std::size_t> const& kept) {
        ++passes;
        auto text = std::string {};
        for (auto const index: std::views::iota(std::size_t { 0 }, std::size_t { 200 }))
            text += std::format(
                "{} v{} = {}\n", kept.contains(index) ? "let  " : "let", index, kept.contains(index) ? 1 : 2);
        return text;
    };
    auto const result = endo::format::verified(source, "test.endo", file, faulty);
    REQUIRE(result.has_value());
    CHECK(result->text == source);
    CHECK(std::ranges::count(result->faults, '\n') == 200);
    CHECK(passes == 2);
}

TEST_CASE("StrictFormatter: two comments that moved in one statement keep that statement only", "[format]")
{
    auto const source = std::string { "let a = 1\nlet b =\n    # x\n    # y\n    2\n" };
    auto diagnostics = frontend::Diagnostics { "test.endo" };
    auto const file = frontend::syntax::parse(source, "test.endo", diagnostics);
    auto const faulty = [&](std::set<std::size_t> const& kept) {
        CHECK_FALSE(kept.contains(0));
        return kept.contains(1) ? source : std::string { "let a = 1\n# x\n# y\nlet b =\n    2\n" };
    };
    auto const result = endo::format::verified(source, "test.endo", file, faulty);
    REQUIRE(result.has_value());
    CHECK(result->text == source);
    CHECK(std::ranges::count(result->faults, '\n') == 1);
}

TEST_CASE("StrictFormatter: a comment in the middle of code is no mistake of anybody", "[format]")
{
    check({
        {
            "kept without a message",
            "let x = f (* a *) 1\n",
            "let x = f (* a *) 1\n",
        },
        {
            "as a statement",
            "f (* a *) 1\nlet   y = 2\n",
            "f (* a *) 1\nlet y = 2\n",
        },
        {
            "with what is switched off in it",
            "let g () =\n    let y = f (* a *) 1\n    # endo format off\n    y\nlet   z = 2\n",
            "let g () =\n    let y = f (* a *) 1\n    # endo format off\n    y\nlet   z = 2\n",
        },
        {
            "with a comment at its end",
            "let g () =\n    let y = f (* a *) 1\n    y\n    # done\n\nlet   z = 2\n",
            "let g () =\n    let y = f (* a *) 1\n    y\n    # done\n\nlet z = 2\n",
        },
    });
}

TEST_CASE("StrictFormatter: no keyword goes behind a command on its line", "[format]")
{
    check({
        { "try",
          "try\n    & no-such-program\nwith\n| Error e -> println e.message\n",
          "try\n    & no-such-program\nwith\n| Error e -> println e.message\n" },
    });
}

TEST_CASE("StrictFormatter: a comment in front of the braces of a record stays there", "[format]")
{
    constexpr auto Above =
        "type W =\n    # above\n    {\n        f1: str;\n        # between\n        f2: str\n    }\n";
    constexpr auto Behind = "type W = # behind\n    {\n        f1: str\n    }\n";
    check({
        { "above", "type W =\n    # above\n    { f1: str\n      # between\n      f2: str }\n", Above },
        { "above, formatted", Above, Above },
        { "behind", "type W = # behind\n    { f1: str }\n", Behind },
        { "behind, formatted", Behind, Behind },
    });
}

TEST_CASE("StrictFormatter: a brace stays behind the word in front of it", "[format]")
{
    check({
        { "lazy on one line", "let x = lazy { 42 }\n", "let x = lazy { 42 }\n" },
        { "lazy on several lines",
          "let x = lazy {\n    println \"computing\"\n    42\n}\n",
          "let x = lazy {\n    println \"computing\"\n    42\n}\n" },
        { "lazy with the brace below",
          "let x =\n    lazy\n        {\n            println \"a\"\n            1\n        }\n",
          "let x = lazy {\n    println \"a\"\n    1\n}\n" },
        { "a function",
          "let f = fun x -> {\n    println x\n    x\n}\n",
          "let f = fun x -> {\n    println x\n    x\n}\n" },
        { "a function without braces",
          "let f = fun x ->\n    println x\n    x\n",
          "let f = fun x ->\n    println x\n    x\n" },
        { "a definition",
          "let f () = {\n    println \"a\"\n    1\n}\n",
          "let f () = {\n    println \"a\"\n    1\n}\n" },
        { "a branch and a loop",
          "if true then {\n    println \"a\"\n    println \"b\"\n}\nfor x in [1] do {\n    println x\n    "
          "println x\n}\n",
          "if true then {\n    println \"a\"\n    println \"b\"\n}\nfor x in [1] do {\n    println x\n    "
          "println x\n}\n" },
    });
}

TEST_CASE("StrictFormatter: line ends and the byte order mark", "[format]")
{
    CHECK(formatted("let x = 1\r\nlet y = 2\r\n") == "let x = 1\nlet y = 2\n");
    CHECK(formatted("\xEF\xBB\xBFlet x = 1\n") == "let x = 1\n");
    CHECK(formatted("let s = \"a\r\nb\"\r\n") == "let s = \"a\r\nb\"\n");
}

TEST_CASE("StrictFormatter: a file with a mistake is left alone", "[format]")
{
    auto const result = formatStrict("let = 1\n", "test.endo");
    REQUIRE(!result.has_value());
    CHECK(result.error().contains("test.endo"));
}

namespace
{

/// @return The files of the strict tests that have no mistake of syntax.
[[nodiscard]] std::vector<std::pair<std::string, std::string>> strictPrograms()
{
    auto files = std::vector<std::filesystem::path> {};
    for (auto const& entry: std::filesystem::recursive_directory_iterator(ENDO_STRICT_TESTS_DIR))
        if (entry.path().extension() == ".endo")
            files.push_back(entry.path());
    std::ranges::sort(files);

    auto programs = std::vector<std::pair<std::string, std::string>> {};
    for (auto const& path: files)
    {
        auto stream = std::ifstream { path, std::ios::binary };
        auto source = std::string { std::istreambuf_iterator<char> { stream }, {} };
        auto diagnostics = frontend::Diagnostics { path.string() };
        static_cast<void>(frontend::syntax::parse(source, path.string(), diagnostics));
        if (!diagnostics.hasErrors())
            programs.emplace_back(path.string(), std::move(source));
    }
    return programs;
}

/// @return A source with something put around each of its lines.
[[nodiscard]] std::string withAroundEachLine(std::string_view source,
                                             std::string_view above,
                                             std::string_view behind)
{
    auto result = std::string {};
    for (auto const part: source | std::views::split('\n'))
    {
        auto const line = std::string_view { part };
        result += above;
        result += line;
        result += line.empty() ? std::string_view {} : behind;
        result += '\n';
    }
    return result;
}

/// @return For each comment of a file, how many characters of code stand in front of it. White space and the
///         separators `;` and `,`, which a line break can replace, do not count, nor do parentheses, which a
///         type can lose.
[[nodiscard]] std::vector<std::size_t> commentPlaces(std::string const& source,
                                                     frontend::syntax::File const& file)
{
    auto const lines = frontend::SourceLines { source };
    auto places = std::vector<std::size_t> {};
    auto code = std::size_t { 0 };
    auto at = std::size_t { 0 };
    for (auto const& comment: file.comments)
    {
        auto const start = lines.offsetOf(frontend::startOf(comment.range));
        auto const written = std::string_view { source }.substr(at, start - at);
        code += static_cast<std::size_t>(std::ranges::count_if(
            written, [](char byte) { return !std::string_view { " \t\r\n;,()" }.contains(byte); }));
        places.push_back(code);
        at = lines.offsetOf(frontend::endOf(comment.range));
    }
    return places;
}

/// Formats a source, and checks tree, comments and that a second run changes nothing. A source that the
/// change has made wrong is left out.
/// @return Whether it was checked.
bool checkKept(std::string const& name, std::string const& source, endo::format::FormatConfig const& config)
{
    auto diagnostics = frontend::Diagnostics { name };
    auto const before = frontend::syntax::parse(source, name, diagnostics);
    if (diagnostics.hasErrors())
        return false;
    INFO(name);
    auto const result = formatStrict(source, name, config);
    if (!result)
    {
        FAIL_CHECK(result.error());
        return true;
    }
    // Not once may the formatter have to leave a statement as written.
    INFO(result->faults);
    CHECK(result->faults.empty());
    auto again = frontend::Diagnostics { name };
    auto const after = frontend::syntax::parse(result->text, name, again);
    CHECK(!again.hasErrors());
    CHECK(frontend::syntax::print(after) == frontend::syntax::print(before));
    CHECK(commentPlaces(result->text, after) == commentPlaces(source, before));
    auto const second = formatStrict(result->text, name, config);
    CHECK((second ? second->text : second.error()) == result->text);
    return true;
}

} // namespace

TEST_CASE("StrictFormatter: the strict tests keep their tree and comments", "[format][corpus]")
{
    auto const programs = strictPrograms();
    CHECK(programs.size() > 300);
    for (auto const& [name, source]: programs)
        checkKept(name, source, {});
}

TEST_CASE("StrictFormatter: the same with narrow lines", "[format][corpus]")
{
    auto narrow = endo::format::FormatConfig {};
    narrow.maxLineWidth = 30;
    for (auto const& [name, source]: strictPrograms())
        checkKept(name, source, narrow);
}

TEST_CASE("StrictFormatter: the same with a comment around each line", "[format][corpus]")
{
    auto checked = 0;
    for (auto const& [name, source]: strictPrograms())
    {
        checked += checkKept(name, withAroundEachLine(source, "", " # behind"), {}) ? 1 : 0;
        checked += checkKept(name, withAroundEachLine(source, "# above\n", ""), {}) ? 1 : 0;
    }
    CHECK(checked > 400);
}
