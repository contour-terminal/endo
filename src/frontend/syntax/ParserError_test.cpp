// SPDX-License-Identifier: Apache-2.0
// What the parser says about sources with mistakes, and that none of them can harm it.
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <catch2/matchers/catch_matchers_container_properties.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <frontend/syntax/TestParser.hpp>

using namespace endo::frontend::syntax;
using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::IsEmpty;
using testing::isSound;
using testing::parsed;
using testing::shown;

namespace
{

/// A source with one mistake.
struct Mistake
{
    std::string_view source;
    uint32_t line;            ///< Where the error is.
    uint32_t column;          ///< Where the error is.
    std::string_view message; ///< The message, or a part of it.
    std::string_view hint;    ///< A part of the hint; empty if it does not matter.
};

/// Checks that there is one error, and what it says.
void checkMistake(Mistake const& mistake)
{
    auto const result = parsed(mistake.source);
    CAPTURE(mistake.source, shown(result, mistake.source));
    // A REQUIRE that fails throws, and AddressSanitizer then stops the whole program with a false alarm.
    CHECK(result.diagnostics.size() == 1);
    if (result.diagnostics.size() != 1)
        return;
    auto const& error = result.diagnostics.front();
    CHECK_THAT(error.message, ContainsSubstring(std::string { mistake.message }));
    CHECK(error.range.line == mistake.line);
    CHECK(error.range.column == mistake.column);
    CHECK_THAT(error.hint, ContainsSubstring(std::string { mistake.hint }));
}

/// A text repeated.
[[nodiscard]] std::string repeated(std::string_view text, std::size_t count)
{
    auto result = std::string {};
    result.reserve(text.size() * count);
    for ([[maybe_unused]] auto const index: std::views::iota(std::size_t { 0 }, count))
        result += text;
    return result;
}

/// Checks what holds for every source: it is read without a crash, errors have places in the file,
/// no two are at the same place, and the tree is sound.
/// @return The number of errors.
std::size_t checkRobust(std::string const& source)
{
    auto const result = parsed(source);
    auto const text = print(result.file);
    auto places = std::vector<std::pair<uint32_t, uint32_t>> {};
    for (auto const& diagnostic: result.diagnostics)
        places.emplace_back(diagnostic.range.line, diagnostic.range.column);
    auto const hasPlaces =
        std::ranges::all_of(places, [](auto const& place) { return place.first > 0 && place.second > 0; });
    std::ranges::sort(places);
    if (!hasPlaces || std::ranges::adjacent_find(places) != places.end() || !isSound(result.file))
    {
        CAPTURE(source, shown(result, source), text);
        FAIL_CHECK("an error without a place, two at the same place, or a tree that is not sound");
    }
    return places.size();
}

/// Numbers that look random and are the same on every platform and in every run.
struct Random
{
    uint64_t state; ///< The last number; not 0.

    /// @return The next number.
    [[nodiscard]] uint64_t next() noexcept
    {
        constexpr auto Factor = uint64_t { 48'271 };
        constexpr auto Modulus = uint64_t { 2'147'483'647 };
        state = state * Factor % Modulus;
        return state;
    }
};

/// Sources that contain every construct, without mistakes.
constexpr auto Programs = std::to_array<std::string_view>({
    R"(let rec fact (n: i64): i64 =
    if n <= 1 then 1
    elif n == 2 then 2
    else n * fact (n - 1)
and other x = x[0].a?.b ?| -1

print (fact 5)
)",
    R"(let classify n =
    match n, true with
    | 0, _ -> "zero"
    | Some (x, 'y'), false when x > 1 && !y ->
        let mut z = x
        z <- z ** 2
        $"a{z + 1}b{{c}}{f "x"}"
    | _ -> (* a
 comment *) 'other'
)",
    R"(for (a, b) in [for x in 1..2..9 when p x -> (x, x)] do
    while a < b do
        if a == 5MB then break else continue
        r.value <- xs |> filter (_ != 0) |> map _.name
)",
    R"(let r = { base with
    a = fun x y -> { let q = x; q :: ys @ zs }
    b = 1.5h }
try seq { yield 1; yield! rest } with
| Error e -> lazy e
try f >> g << h finally close ()
let s = let t = 5 in t % 2
)",
    R"(uses fs.read, net

import Tools.Text
open Math with (square, cube)

module Shapes =
    type Shape<'a, 'n: bigint> =
        | Circle of radius: f64
        | Poly of list<(f64 where self > 0.0)> * Vec<('a, i64), ('n + 1)>
        | Empty
    type Range = { low: i64; high: i64 -> str } where self.low < 9
    let private area { low; high = Some h; _ } = h
let total = 1
)",
    R"(let rec at (xs: list<'a>) (i: i64 where i >= 0) (f: (x: 'a) -> str uses net): 'a
    uses fs.read, env
    requires i < length xs && forall (_ != "") xs
    ensures result == 'n
    decreases (xs, i)
  = match xs, i with
    | first :: _, 0 -> first
    | [_; b] as all, 1 | _ :: (b :: all), 1 ->
        assert length all > 1
        assume b > 0 because "checked"
        b
    | { x = 'a' | 'b' }, _ -> unreachable
)",
    R"(let Counter with
    get (): i64 = count
    and set (v) =
        while v > 0 do
            invariant v >= 0
            decreases v
            count <- v
let export HOME = 'x'
'text' |> print
)",
    R"cmd(let deploy (host: str) ...args =
    let log = (& git log --format='%H %s' -n 5 | (lines))?
    & { TOKEN = env "T" ?| ""; N = 1 } ./deploy.sh ...args --to=$"{host}/x {f { a = "}" }}"
    match log with
    | [] -> & echo "none" ~/x *.txt file{1,2} [a-z]? > out.txt 2>&1
    | first :: _ ->
        & grep (first) a#b http://x/y  # comment
            -v é
            | head -n 1 | "sort" (* c *) -u
    | _ -> & 7z a x.7z ...(f args) &>> log
if (& test -f x) then
    & rm (x) -- -
else & true

[(& a b); (& c)] |> each (fun x -> & echo (x))
let t = & date
    | (trim)
)cmd",
});

/// Programs without strings and comments of several lines, into which clauses are put.
constexpr auto ClausePrograms = std::to_array<std::string_view>({
    R"(let f x
    requires x > 0
    ensures (if x > 1 then result > 0 else result == 0
        && result < 100)
  = xs |>
    map (fun y ->
        let z = y +
            1
        z)
    |> sum)",
    R"(module M =
    type T = { a: i64 where a > 0
               b: list<i64> }
    module N =
        let g (x: i64 where x > 0): i64 -> i64
            uses net
            requires p x &&
                q x
            decreases x
          = fun y ->
            let h z
                ensures result ==
                    z
              = z
            h (x,
               y)
    let c = [1;
             2])",
    R"(let outer a =
    let inner b
        requires a > b
      = match a with
        | 0 when b >
            1 -> { v = b
                   w = a }
        | _ -> { r with
            v = 1 }
    while a > 0 &&
        b do
        invariant a >= 0
        decreases a
        if a == b then
            a <- a - 1
        else
            a <- inner (a -
                2)
    for x in [for y in ys -> y] do
        assert x ?|
            true
    inner a)",
    R"(let X with
    get () = x
    and set (v) =
        x <- v
let rec even n
    decreases n
  = n == 0 || odd (n - 1)
and odd n
    decreases n
  = try even (n - 1) with
    | Error e -> lazy e
assume even 2 because "a"
if even 2 then
    seq { yield 1
          yield 2 }
else xs[0])",
    R"cmd(let deploy (host: str) ...args =
    let log = (& git log --format='%H %s' -n 5 | (lines))?
    & { TOKEN = env "T" ?| ""; N = 1 } ./deploy.sh ...args --to=$"{host}/x {f { a = "}" }}"
    match log with
    | [] -> & echo "none" ~/x *.txt file{1,2} [a-z]? > out.txt 2>&1
    | first :: _ ->
        & grep (first) a#b http://x/y  # comment
            -v é
            | head -n 1 | "sort" (* c *) -u
    | _ -> & 7z a x.7z ...(f args) &>> log
if (& test -f x) then
    & rm (x) -- -
else & true

[(& a b); (& c)] |> each (fun x -> & echo (x))
let t = & date
    | (trim)
)cmd",
});

/// Ends of lines behind which an expression, or something else, is missing.
constexpr auto LineEndings = std::to_array<std::string_view>({
    "|>",
    "&&",
    "||",
    "==",
    "!=",
    "<",
    "<=",
    ">",
    ">=",
    ">>",
    "<<",
    "::",
    "@",
    "..",
    "+",
    "-",
    "*",
    "/",
    "%",
    "**",
    "<-",
    "?|",
    ",",
    ";",
    "=",
    "->",
    ":",
    "(",
    "[",
    "{",
    "xs[",
    "$\"{",
    "f (a,",
    "{ a =",
    ".",
    "?.",
    "!",
    "|",
    "if",
    "if a then",
    "a then",
    "else",
    "match a with",
    "with",
    "try",
    "fun",
    "fun x ->",
    "lazy",
    "let y =",
    "let y = 1 in",
    "in",
    "do",
    "when",
    "where",
    "assert",
    "not",
    "and",
    "as",
    "because",
    "a b",
});

/// @param source A program into which a clause has been put, on a line of its own.
/// @param clause The clause: its word and the operand `qq`.
/// @return Whether the program has no mistake, although the clause is not in the tree. An operand can go on
///         in the next line.
[[nodiscard]] bool losesClause(std::string_view source, std::string_view clause)
{
    auto const result = parsed(source);
    if (!result.diagnostics.empty())
        return false;
    auto const text = print(result.file);
    auto const start = std::format("({} ", clause.substr(0, clause.find(' ')));
    auto position = text.find(start);
    while (position != std::string::npos)
    {
        auto operand = std::string_view { text }.substr(position + start.size());
        while (operand.starts_with('(') && operand.contains(' '))
            operand.remove_prefix(operand.find(' ') + 1);
        if (operand.starts_with("qq"))
            return false;
        position = text.find(start, position + 1);
    }
    return true;
}

} // namespace

TEST_CASE("Mistakes with a message of their own", "[frontend][parser]")
{
    checkMistake(GENERATE(values<Mistake>({
        { "let x = 1\nprint \"Hello, $name\"", 2, 15, "use $\"Hello, {name}\"", "\\$" },
        { "f \"${a} {b} \\\"c\\\"\"", 1, 4, "use $\"{a} {{b}} \\\"c\\\"\"", "" },
        { "f \"a $(date)\"\ng", 1, 6, "'$(…)' is not available in files", "(& date)?" },
        { "f $HOME", 1, 3, "'$HOME' is not available in files", "env \"HOME\"" },
        { "f $1", 1, 3, "'$1' is not available in files", "'args'" },
        { "f `date`", 1, 3, "backticks are not available in files", "(& date)?" },
        { "return 1", 1, 1, "'return' is not available in files", "the last expression" },
        { "let f x =\n    return 1\nf 1", 2, 5, "'return' is not available in files", "" },
        { "let f x =\n\tlet y = x\n\ty\nf 1", 2, 1, "use spaces for indentation", "" },
        { "let x=5", 1, 5, "'x=5' is read as one word", "put spaces around the '='" },
        { "f xs@ys", 1, 3, "'xs@ys' is read as one word", "put spaces around the '@'" },
        { "f 5kg", 1, 4, "'kg' is not a unit", "KB" },
        { "f 0x", 1, 3, "the number '0x' is not complete", "" },
        { "f 'abc\ng", 1, 3, "the string that starts here is not closed", "" },
        { "f \"abc\ng", 1, 3, "the string that starts here is not closed", "" },
        { "f $\"abc{x}\ng", 1, 3, "the string that starts here is not closed", "" },
        { "f 1\n(* abc\ng", 2, 1, "the comment that starts here is not closed", "'*)'" },
        { "f (1\n(* abc\ng", 2, 1, "the comment that starts here is not closed", "'*)'" },
        { "$\"a{$\"b\"}\"", 1, 5, "an interpolated string cannot stand inside", "'let'" },
        { "f \xFF", 1, 3, "not valid UTF-8", "" },
        { "f a\u00A0b", 1, 3, "the character U+00A0", "" },
        { "f 1 = 2", 1, 5, "expected the end of the statement, but found '='", "'x == …' compares" },
        { "f x <- 1", 1, 1, "the left side of '<-' cannot be changed", "let mut" },
        { "let mutable x = 1", 1, 5, "'mutable'", "write 'let mut'" },
        { "let mutable x: i64 = 1", 1, 5, "'mutable'", "write 'let mut'" },
        { "let export mutable X = 1", 1, 12, "'mutable'", "write 'let mut'" },
        { "let private mutable x = 1", 1, 13, "'mutable'", "write 'let mut'" },
        { "let mutable (a, b) = 1", 1, 5, "'mutable'", "write 'let mut'" },
        { "let mutable [a; b] = 1", 1, 5, "'mutable'", "write 'let mut'" },
        { "let mutable { a = b } = 1", 1, 5, "'mutable'", "write 'let mut'" },
        { "let as = 1", 1, 5, "'as' is a reserved word", "choose another name" },
        { "let f (as: i64) = 1", 1, 8, "'as' is a reserved word", "choose another name" },
        { "fun as -> 1", 1, 5, "'as' is a reserved word", "choose another name" },
        { "type as = i64", 1, 6, "'as' is a reserved word", "choose another name" },
        { "x + as", 1, 5, "'as' is a reserved word", "choose another name" },
        { "let mut use x = 1", 1, 9, "'use' cannot follow", "" },
        { "xs.[0]", 1, 4, "expected the name of a field, but found '['", "xs[i]" },
        { "x ^ 2", 1, 3, "but found '^'", "'**'" },
    })));
}

TEST_CASE("Something is missing", "[frontend][parser]")
{
    checkMistake(GENERATE(values<Mistake>({
        { "let f (x: int, y: int) = x",
          1,
          14,
          "expected ')'",
          "in parentheses of its own: (x: i64) (y: i64)" },
        { "{ name: \"a\" }", 1, 7, "expected '='", "name = \"a\"" },
        { "{ r with name: 1 }", 1, 14, "expected '='", "name = \"a\"" },
        // if
        { "if a b\nf",
          1,
          7,
          "expected 'then' after the condition of the 'if' at 1:1, but found the end of the line",
          "" },
        { "if a = 1 then b",
          1,
          6,
          "expected 'then' after the condition of the 'if' at 1:1, but found '='",
          "'=='" },
        { "if then b", 1, 4, "expected an expression after 'if', but found 'then'", "" },
        { "if a then\nf", 1, 10, "expected a body after the 'then' of the 'if' at 1:1", "further right" },
        { "if a then b else",
          1,
          17,
          "expected a body after the 'else' of the 'if' at 1:1, but found the end of the file",
          "" },
        { "if a then b elif c d", 1, 21, "expected 'then' after the condition of the 'elif' at 1:13", "" },
        { "else b", 1, 1, "expected an expression, but found 'else'", "" },
        // match and try
        { "match x\n| 1 -> 2",
          1,
          8,
          "expected 'with' after the value of the 'match' at 1:1, but found the end of the line",
          "" },
        { "match x with\nf", 1, 13, "expected '| pattern -> value' for the 'match' at 1:1", "" },
        { "match x with | 1 2",
          1,
          18,
          "expected '->' after the pattern of the '|' at 1:14, but found '2'",
          "" },
        { "match x with | 1 => 2", 1, 18, "expected '->' after the pattern", "not '=' or '=>'" },
        { "match x with | 1 when a = 2", 1, 25, "expected '->' after the condition of the '|' at 1:14", "" },
        { "match x with | -> 2", 1, 16, "expected a name or pattern, but found '->'", "" },
        { "match x with | 1 ->\nf", 1, 20, "expected a body after the '->' of the '|' at 1:14", "" },
        { "try a\nf", 1, 6, "expected 'with' or 'finally' after the body of the 'try' at 1:1", "" },
        // definitions
        { "let x 5", 1, 7, "expected '=' after the name in the 'let' at 1:1, but found '5'", "" },
        { "let x\nf",
          1,
          6,
          "expected '=' after the name in the 'let' at 1:1, but found the end of the line",
          "" },
        { "let x =\nf", 1, 8, "expected a body after the '=' of the 'let' at 1:1", "" },
        { "let = 5", 1, 5, "expected a name or pattern, but found '='", "" },
        { "let type = 5", 1, 5, "expected a name, but found 'type'", "choose another name" },
        { "let f (x = 5", 1, 10, "expected ')' to close the '(' at 1:7, but found '='", "" },
        { "let f (x: ) = 5", 1, 11, "expected a type, but found ')'", "" },
        { "f (let x = 5)", 1, 13, "expected 'in' after the 'let' at 1:4, but found ')'", "" },
        // lambdas and loops
        { "fun -> 1", 1, 5, "expected a parameter behind the 'fun' at 1:1", "fun () -> value" },
        { "fun x = 1", 1, 7, "expected '->' after the parameters of the 'fun' at 1:1", "" },
        { "while a\n    b\nc", 1, 8, "expected 'do' after the condition of the 'while' at 1:1", "" },
        { "for x xs do b", 1, 7, "expected 'in' after the name in the 'for' at 1:1, but found 'xs'", "" },
        { "for x in xs\nb", 1, 12, "expected 'do' after the list in the 'for' at 1:1", "" },
        { "a + while b do c",
          1,
          5,
          "expected an expression after '+', but found 'while'",
          "a statement, not a value" },
        // brackets
        { "f (a + b\nlet g = 1",
          1,
          9,
          "expected ')' to close the '(' at 1:3, but found the end of the line",
          "" },
        { "f (a + b", 1, 9, "expected ')' to close the '(' at 1:3, but found the end of the file", "" },
        { "f (a]", 1, 5, "expected ')' to close the '(' at 1:3, but found ']'", "" },
        { "f a)", 1, 4, "expected the end of the statement, but found ')'", "" },
        { "[1 2)", 1, 5, "expected ']' to close the '[' at 1:1, but found ')'", "separated by ';'" },
        { "xs[1; 2]", 1, 5, "expected ']' to close the '[' at 1:3, but found ';'", "a space before" },
        { "[for x in xs x]", 1, 15, "expected '->' after the list in the 'for' at 1:2", "" },
        { "{}", 1, 1, "there is nothing between the braces", "()" },
        { "{ a = 1, b = 2 }",
          1,
          8,
          "expected '}' to close the '{' at 1:1, but found ','",
          "separated by ';'" },
        { "{ a = }", 1, 7, "expected an expression after '=', but found '}'", "" },
        { "{ r with }", 1, 10, "expected a field in the '{' at 1:1, but found '}'", "" },
        { "{ let x = 1\nlet y = 2",
          1,
          12,
          "expected '}' to close the '{' at 1:1, but found the end of the line",
          "" },
        { "$\"a{b\"", 1, 6, "the string that starts here is not closed", "'}' is missing" },
        { "$\"a{}\"", 1, 5, "expected an expression after '{', but found '}'", "" },
        { "seq [1]", 1, 5, "expected '{' after the 'seq' at 1:1, but found '['", "" },
        // operators
        { "a +\nb", 1, 4, "expected an expression after '+', but found the end of the line", "" },
        { "a + * b", 1, 5, "expected an expression after '+', but found '*'", "" },
        { "a.", 1, 3, "expected the name of a field, but found the end of the file", "" },
        // layout
        { "let f x =\n        a\n    b\nf 1",
          3,
          5,
          "the indentation of this line matches no statement above it",
          "" },
        { "let f x =\n    let y = 1\n      let z = 2\n    y\nf 1",
          3,
          7,
          "indented further than the statement above it",
          "" },
    })));
}

TEST_CASE("A missing 'then' or 'do' is reported where the condition ends", "[frontend][parser]")
{
    checkMistake(GENERATE(values<Mistake>({
        { "while x < 5\n    x <- x + 1",
          1,
          12,
          "expected 'do' after the condition of the 'while' at 1:1",
          "" },
        { "while x < 5\nx <- x + 1", 1, 12, "expected 'do' after the condition of the 'while' at 1:1", "" },
        { "while x < 5\n    let y = 1\n    f y",
          1,
          12,
          "expected 'do' after the condition of the 'while'",
          "" },
        { "if x < 5\n    x <- 1", 1, 9, "expected 'then' after the condition of the 'if' at 1:1", "" },
        { "if x < 5\n    f x\nelse g", 1, 9, "expected 'then' after the condition of the 'if' at 1:1", "" },
        { "if a then b\nelif x\n    y <- 1",
          2,
          7,
          "expected 'then' after the condition of the 'elif' at 2:1",
          "" },
        { "for x in xs\n    y <- x", 1, 12, "expected 'do' after the list in the 'for' at 1:1", "" },
        { "match x\n| 1 -> a", 1, 8, "expected 'with' after the value of the 'match' at 1:1", "" },
        { "match x, y\n| _ -> a", 1, 11, "expected 'with' after the value of the 'match' at 1:1", "" },
        { "while x < 5 x <- 1",
          1,
          15,
          "expected 'do' after the condition of the 'while' at 1:1, but found '<-'",
          "" },
        { "while x <- 5 do f",
          1,
          9,
          "expected 'do' after the condition of the 'while' at 1:1, but found '<-'",
          "" },
        // An operator at the start of a line continues the condition.
        { "while a\n  && b\n    x <- 1",
          2,
          7,
          "expected 'do' after the condition of the 'while' at 1:1",
          "" },
        { "while f a\n    b\n    && c\n    x <- 1", 3, 9, "expected 'do' after the condition of", "" },
        { "if xs\n   |> isEmpty\n    f x", 2, 14, "expected 'then' after the condition of", "" },
        // The condition of the inner `if` is complete.
        { "while (if a\n  b then c)\n    x <- 1",
          2,
          12,
          "expected 'do' after the condition of the 'while' at 1:1",
          "" },
    })));
}

TEST_CASE("A condition can go on in the next line", "[frontend][parser]")
{
    auto const* const source =
        GENERATE("while f a\n    b do c", "if a\n    && b then c", "match a |>\n    f with | _ -> 1");
    CAPTURE(source);
    CHECK_THAT(parsed(source).diagnostics, IsEmpty());
}

TEST_CASE("Lines and arms that fit nowhere", "[frontend][parser]")
{
    checkMistake(GENERATE(values<Mistake>({
        { "let r = match a with\n        | 0 -> b\n    | _ -> c",
          3,
          5,
          "this arm is in the column of no arm above it",
          "same column" },
        { "match a with\n| 0 ->\n    let r = match b with\n            | 1 -> c\n        | 2 -> d",
          5,
          9,
          "this arm is in the column of no arm above it",
          "same column" },
        { "xs\n@ ys", 2, 1, "a line that starts with '@' in this column continues nothing", "indent it" },
        { "x\n:: ys", 2, 1, "a line that starts with '::' in this column continues nothing", "indent it" },
        { "let f x =\n    xs\n    @ ys",
          3,
          5,
          "a line that starts with '@' in this column continues nothing",
          "indent it" },
        { "let f x =\n    a\n    == b\nf", 3, 5, "a line that starts with '==' in this column", "indent it" },
        { "let r =\n    xs\n|> f", 3, 1, "a line that starts with '|>' in this column", "indent it" },
        { "while a do f\n|> g", 2, 1, "a line that starts with '|>' in this column", "indent it" },
        { "while a do\n    f\n|> g", 2 + 1, 1, "a line that starts with '|>' in this column", "indent it" },
    })));
}

TEST_CASE("Indented lines with an operator behind a body on the line", "[frontend][parser]")
{
    checkMistake(GENERATE(values<Mistake>({
        { "while p do f\n    |> g", 2, 5, "a 'while' has no value", "put the body on lines of its own" },
        { "let h x =\n    while p do f\n      |> g\n    x", 3, 7, "a 'while' has no value", "of its own" },
        { "for x in xs do f\n    && g", 2, 5, "a 'for' has no value", "put the body on lines of its own" },
        { "if a then b\n    |> f\nelse c", 2, 5, "this line belongs to the whole 'if'", "lines of its own" },
        { "if a then b\n|> f\nelse c", 2, 1, "this line belongs to the whole 'if'", "lines of its own" },
        { "if q then\n    if a then b\n      |> f\n    else c",
          3,
          7,
          "whole 'if', but the 'else' at 4:5",
          "" },
        { "let r =\n    if a then b\n      |> f\n    elif c then d",
          3,
          7,
          "this line belongs to the whole 'if', but the 'elif' at 4:5 still belongs to it",
          "lines of its own" },
        // In brackets, the line applies to everything in them.
        { "(if a then b\n    && c\n else d)", 2, 5, "whole 'if', but the 'else' at 3:2", "of its own" },
        { "(if a then\n    b\n   && c\n elif d then e)", 3, 4, "whole 'if', but the 'elif'", "" },
        { "(match a with\n | A -> b\n        && c\n | B -> d)",
          3,
          9,
          "this line belongs to the whole 'match', but the '|' at 4:2 still belongs to it",
          "put the body on lines of its own" },
        { "match a with\n| A -> b\n       && c\n| B -> d",
          3,
          8,
          "this line belongs to the whole 'match', but the '|' at 4:1 still belongs to it",
          "put the body on lines of its own" },
        { "(try a with\n | A -> b\n        && c\n | B -> d)", 3, 9, "belongs to the whole 'try'", "" },
        { "(fun x -> while a do b\n   |> c)", 2, 4, "a 'while' has no value", "of its own" },
        { "(fun x ->\n   while a do b\n   |> c)", 3, 4, "a 'while' has no value", "" },
        { "(fun x ->\n   for y in x do\n       b\n     |> c)", 4, 6, "a 'for' has no value", "" },
    })));
}

TEST_CASE("A line in brackets beside one with an operator", "[frontend][parser]")
{
    checkMistake(GENERATE(values<Mistake>({
        { "(a\n |> f\n b)", 3, 2, "not further right than the one that starts with '|>' at 2:2", "indent" },
        { "(a\n   && b\n c)", 3, 2, "not further right than the one that starts with '&&' at 2:4", "" },
        { "(a\n && b\n == c)", 3, 2, "not further right than the one that starts with '&&' at 2:2", "" },
        { "(if a then b else c\n   |> f\n   d)", 3, 4, "that starts with '|>' at 2:4", "" },
        { "(match a with | _ -> b\n   |> f\n  d)", 3, 3, "that starts with '|>' at 2:4", "" },
        { "(lazy a\n   |> f\n   d)", 3, 4, "that starts with '|>' at 2:4", "" },
        { "(fun x -> x\n   |> f\n   d)", 3, 4, "that starts with '|>' at 2:4", "" },
        { "import as", 1, 8, "'as' is a reserved word", "" },
        { "module as = 1", 1, 8, "'as' is a reserved word", "" },
        { "fun x as -> 1", 1, 7, "'as' is a reserved word", "" },
    })));
}

TEST_CASE("Characters that look like others or like nothing", "[frontend][parser]")
{
    checkMistake(GENERATE(values<Mistake>({
        { "print \u201Chello\u201D",
          1,
          7,
          "the character '\u201C' has no meaning here",
          "use straight quotes" },
        { "print \u201Chello world\u201D", 1, 7, "the character '\u201C'", "use straight quotes" },
        { "let a = don\u2019t", 1, 12, "the character '\u2019'", "use straight quotes" },
        { "let a = \u2018b\u2019", 1, 9, "the character '\u2018'", "use straight quotes" },
        { "let a\u200Bb = 1", 1, 6, "invisible character U+200B", "delete it" },
        { "f \u200B x", 1, 3, "invisible character U+200B", "delete it" },
        { "f x\u200D", 1, 4, "invisible character U+200D", "" },
        { "f\u200F x", 1, 2, "invisible character U+200F", "" },
        { "f\u2060 x", 1, 2, "invisible character U+2060", "" },
        { "f\n\uFEFFx", 2, 1, "invisible character U+FEFF", "" },
        { "f a\u202Eb", 1, 4, "invisible character U+202E", "" },
        { "f a\u061Cb", 1, 4, "invisible character U+061C", "direction" },
        { "f \"a\u061Cb\"", 1, 5, "invisible character U+061C", "direction" },
        { "let \u2066a = 1", 1, 5, "invisible character U+2066", "" },
        { "5\u200B", 1, 2, "invisible character U+200B", "" },
        // In strings and comments, those that change the direction.
        { "f \"a\u202Eb\"", 1, 5, "invisible character U+202E", "direction" },
        { "f 'a\u2069b'", 1, 5, "invisible character U+2069", "direction" },
        { "f $\"a\u202A{b}\"", 1, 6, "invisible character U+202A", "direction" },
        { "f // a\u2067b", 1, 7, "invisible character U+2067", "direction" },
        { "(* a\n \u2066 *) f", 2, 2, "invisible character U+2066", "direction" },
        { "f\n# \u202D", 2, 3, "invisible character U+202D", "direction" },
        // One for a line is enough.
        { "f \"\u202E \u2066 b\u2069\"", 1, 4, "invisible character U+202E", "direction" },
    })));
}

TEST_CASE("Typographic characters in strings and comments", "[frontend][parser]")
{
    auto const* const source = GENERATE("f \"\u201Ca\u201D \u2019 \u200B\"",
                                        "f 'a\u200Db' // \u201Ca\u201D \u200B",
                                        "\uFEFFf x",
                                        "f \u00E4\u00F6");
    CAPTURE(source);
    CHECK_THAT(parsed(source).diagnostics, IsEmpty());
}

TEST_CASE("A character that changes the direction is found behind other mistakes", "[frontend][parser]")
{
    auto const result = parsed("f (\n // \u202E\nlet x = 1\n(* \u2066 *)");
    REQUIRE(result.diagnostics.size() == 3);
    // The missing ')' is noticed after line 2 has been read.
    CHECK(result.diagnostics[0].range.line == 2);
    CHECK(result.diagnostics[1].range.line == 1);
    CHECK(result.diagnostics[2].range.line == 4);
}

TEST_CASE("Mistakes in patterns", "[frontend][parser]")
{
    checkMistake(GENERATE(values<Mistake>({
        { "match x with | [a, b] -> 1",
          1,
          18,
          "expected ']' to close the '[' at 1:16, but found ','",
          "separated by ';'" },
        { "match x with | [a; rest...] -> 1", 1, 24, "expected ']' to close", "first :: rest" },
        { "match x with | [a -> 1", 1, 19, "expected ']' to close the '[' at 1:16", "" },
        { "match x with | {} -> 1", 1, 17, "expected the name of a field, but found '}'", "" },
        { "match x with | { a, b } -> 1", 1, 19, "expected '}' to close", "separated by ';'" },
        { "match x with | { a: 1 } -> 1", 1, 19, "expected '}' to close", "name = pattern" },
        { "match x with | { 1 } -> 1", 1, 18, "expected the name of a field, but found '1'", "" },
        { "match x with | { if } -> 1", 1, 18, "expected the name of a field, but found 'if'", "" },
        { "match x with | a :: -> 1", 1, 21, "expected a name or pattern, but found '->'", "" },
        { "match x with | 1 | -> 1", 1, 20, "expected a name or pattern, but found '->'", "" },
        { "match x with | 1 as 2 -> 1", 1, 21, "expected a name after 'as', but found '2'", "" },
    })));
}

TEST_CASE("Mistakes in types", "[frontend][parser]")
{
    checkMistake(GENERATE(values<Mistake>({
        { "let f (x: string) = x", 1, 11, "there is no type 'string'", "use 'str'" },
        { "let f (x: list<string>) = x", 1, 16, "there is no type 'string'", "use 'str'" },
        { "let x: list<i64 where self > 0> = 1",
          1,
          17,
          "a condition inside '<…>' needs parentheses",
          "(i64 where self > 0)" },
        { "let x: list<i64 -> i64> = 1", 1, 17, "a function type inside '<…>' needs parentheses", "" },
        { "let x: list<i64 = 1", 1, 17, "expected '>' to close the '<' at 1:12, but found '='", "" },
        { "let x: list<> = 1", 1, 13, "expected a type, but found '>'", "" },
        { "let x: = 1", 1, 8, "expected a type, but found '='", "" },
        { "let x: { a: i64 } = 1", 1, 8, "expected a type, but found '{'", "type Point" },
        { "let x: (i64, str = 1", 1, 18, "expected ')' to close the '(' at 1:8", "" },
        { "let x: (a: i64) = 1", 1, 8, "only the parameters of a function type can have names", "" },
        { "let x: i64 where = 1", 1, 18, "expected an expression after 'where'", "" },
        { "let x: str where self != 'abc' = 1",
          1,
          26,
          "a string in a type or clause cannot have single quotes",
          "write \"abc\"" },
        { "let x: str where self != 'Abc' = 1",
          1,
          26,
          "a string in a type or clause cannot have single quotes",
          "write \"Abc\"" },
        { "let x: i64 != 3", 1, 12, "expected '=' after the name in the 'let' at 1:1, but found '!='", "" },
        { "let f (g: a -> b uses) = 1",
          1,
          22,
          "expected an effect such as 'fs.read', or 'none', but found ')'",
          "" },
        { "let f (g: a -> b uses net, none) = 1", 1, 28, "'none' stands alone", "" },
        { "let f (g: a -> b uses none, net) = 1", 1, 23, "'none' stands alone", "" },
    })));
}

TEST_CASE("Mistakes in type declarations", "[frontend][parser]")
{
    checkMistake(GENERATE(values<Mistake>({
        { "type Port = i64", 1, 13, "an alias needs a condition", "type Port = … where" },
        { "type Color = Red | Green", 1, 14, "each case of a union starts with a '|'", "| Red | Green" },
        { "type Box = Box of i64", 1, 12, "each case of a union starts with a '|'", "" },
        { "type T = | a of i64", 1, 12, "the name of a case starts with a capital letter", "" },
        { "type T = | A of i64 where self > 0",
          1,
          21,
          "a condition in a case needs parentheses",
          "(i64 where self > 0)" },
        { "type T = | A of i64 -> i64", 1, 21, "a function type in a case needs parentheses", "" },
        { "type T = | A of x: i64 * str", 1, 26, "either all parts of a case have names, or none has", "" },
        { "type T = |", 1, 11, "expected the name of a case, but found the end of the file", "" },
        { "type T = { x: i64, y: i64 }", 1, 18, "expected '}' to close the '{' at 1:10", "separated by ';'" },
        { "type T = { x = 1 }", 1, 14, "expected ':' and a type after the name of a field", "" },
        { "type T = {}", 1, 11, "expected the name of a field", "" },
        { "type T = { x: string }", 1, 15, "there is no type 'string'", "" },
        { "type T<a> = | A", 1, 8, "expected a type parameter such as 'a, but found 'a'", "" },
        { "type T<'a = | A", 1, 11, "expected '>' to close the '<' at 1:7", "" },
        { "type = i64", 1, 6, "expected the name of the type, but found '='", "" },
        { "type T", 1, 7, "expected '=' after the name in the 'type' at 1:1", "" },
        { "type T =\nf", 1, 9, "expected a type, but found the end of the line", "" },
    })));
}

TEST_CASE("Mistakes in definitions and clauses", "[frontend][parser]")
{
    checkMistake(GENERATE(values<Mistake>({
        { "let global x = 1", 1, 5, "'let global' is not available in files", "'let export'" },
        { "let passthrough x = 1", 1, 5, "'let passthrough' is no longer needed", "remove" },
        { "let mut use x = 1", 1, 9, "'use' cannot follow the words before it", "" },
        { "let export private x = 1", 1, 12, "'private' cannot follow the words before it", "" },
        { "let private = 1", 1, 13, "but found '='", "" },
        { "let export (a, b) = 1", 1, 12, "'export' needs a name, not a pattern", "one 'let' for each name" },
        { "let mut (a, b) = 1", 1, 9, "'mut' needs a name, not a pattern", "one 'let' for each name" },
        { "let mut a, b = 1", 1, 9, "'mut' needs a name, not a pattern", "one 'let' for each name" },
        { "let mut [a] = 1", 1, 9, "'mut' needs a name, not a pattern", "one 'let' for each name" },
        { "let rec { a = b } = 1", 1, 9, "'rec' needs a name, not a pattern", "one 'let' for each name" },
        { "let rec f x = 1\nand (a, b) = 1",
          2,
          5,
          "'rec' needs a name, not a pattern",
          "one 'let' for each name" },
        { "let f (x: i64)\n    requires x > 0\n    uses net\n  = 1",
          3,
          5,
          "'uses' must come before 'requires'",
          "" },
        { "let f (x: i64): i64\n    decreases x\n    ensures x > 0\n  = 1",
          3,
          5,
          "'ensures' must come before 'decreases'",
          "" },
        { "let f x\n    uses net\n    uses env\n  = 1", 3, 5, "'uses' can only stand here once", "commas" },
        { "let f x\n    decreases x\n    decreases y\n  = 1",
          3,
          5,
          "'decreases' can only stand here once",
          "(a, b)" },
        { "let f x\n    requires\n  = 1", 3, 3, "expected an expression, but found '='", "" },
        { "let f x\n    uses\n    requires x\n  = 1", 2, 9, "expected an effect such as 'fs.read'", "" },
        { "let f x\n    requires x = 1\n  = 1",
          2,
          16,
          "this '=' ends the clauses, but there is another one below",
          "" },
        { "let f x\n    requires x\nf", 2, 15, "expected '=' after the name in the 'let' at 1:1", "" },
        { "while a do\n    decreases a\n    invariant b\n    c",
          3,
          5,
          "'invariant' must come before 'decreases'",
          "" },
        { "while a do\n    invariant b\nc",
          2,
          16,
          "expected a statement behind the clauses at the start of the 'while' at 1:1",
          "" },
        { "uses\nf x = 1", 2, 5, "expected the end of the statement, but found '='", "" },
    })));
}

TEST_CASE("A clause where none may stand is an error", "[frontend][parser]")
{
    constexpr auto InLoop = std::string_view { "'invariant' comes first in the body of the loop" };
    constexpr auto BeforeEqual = std::string_view { "'ensures' stands before '='" };
    constexpr auto BetweenHead = std::string_view { "'requires' stands between the head of a function" };
    constexpr auto StartsLine = std::string_view { "'ensures' starts a line of its own" };
    constexpr auto OwnLine = std::string_view { "'decreases' needs a line of its own" };
    checkMistake(GENERATE_COPY(values<Mistake>({
        // Behind the condition of a loop.
        { "while p x\n    invariant q\n  do\n    b", 2, 5, InLoop, "'do'" },
        { "while x > 0\n    invariant x > 0 do\n    b", 2, 5, InLoop, "" },
        { "while x > 0\n    invariant x > 0\n    b", 2, 5, InLoop, "" },
        { "while p x invariant q do\n    b", 1, 11, InLoop, "" },
        { "for x in f xs\n    invariant q do\n    b", 2, 5, InLoop, "" },
        { "while p x\n    requires q do\n    b", 2, 5, BetweenHead, "" },
        // In and behind the body of a loop.
        { "while a do invariant q\n    b", 1, 12, "'invariant' needs a line of its own", "" },
        { "while a do\n    invariant p x decreases y\n    b", 2, 19, OwnLine, "" },
        { "while a do\n    invariant x > 0 decreases y\n    b", 2, 21, OwnLine, "" },
        { "while a do\n    invariant p x requires y\n    b", 2, 19, BetweenHead, "" },
        { "while a do\n    invariant p\n  decreases x\n    b",
          3,
          3,
          "'decreases' starts in the column of the clause above it",
          "" },
        { "while a do b\n    invariant q", 2, 5, InLoop, "" },
        { "while a do\n    b\n      invariant q", 3, 7, "'invariant' stands at the start of the body", "" },
        // Behind the `=` of a definition.
        { "let f x = g x\n  ensures result > 0", 2, 3, BeforeEqual, "" },
        { "let f x = if x then a else b\n  ensures result > 0", 2, 3, BeforeEqual, "" },
        { "let f x = match x with | _ -> b\n  ensures result > 0", 2, 3, BeforeEqual, "" },
        { "let f x = fun y -> y\n  ensures result > 0", 2, 3, BeforeEqual, "" },
        { "let f x = a ?| b\n  ensures result > 0", 2, 3, BeforeEqual, "" },
        { "let f x = let y = 1 in y\n  ensures result > 0", 2, 3, BeforeEqual, "" },
        { "let f x = 1 +\n  ensures result > 0", 2, 3, "'ensures' stands between", "" },
        { "let f x =\n    g x\n  ensures result > 0", 3, 3, BeforeEqual, "" },
        { "let f x =\n    g x\n    ensures result > 0", 3, 5, "'ensures' stands between", "assert" },
        { "let f x =\n    g x\n      ensures result > 0", 3, 7, "'ensures' stands between", "assert" },
        { "let f x = g x\n  ensures -x > 0", 2, 3, BeforeEqual, "" },
        { "let f x = g x\n  ensures\n    x > 0", 2, 3, BeforeEqual, "" },
        { "let f x = g x\n  uses net", 2, 3, "'uses' stands before '='", "" },
        { "let f x = g x\nensures result > 0", 2, 1, "'ensures' stands between", "" },
        { "let X with get () = a\n  ensures p", 2, 3, BeforeEqual, "" },
        // In front of it, but not further right than the definition, or of the wrong kind.
        { "let f x\nrequires x\n  = 1", 2, 1, "'requires' is not further right than its 'let'", "" },
        { "let f x\n    invariant p x\n  = 1", 2, 5, "'invariant' stands at the start of the body", "" },
        { "let f x\n    requires p x invariant y\n  = 1",
          2,
          18,
          "'invariant' stands at the start of the body",
          "" },
        // Behind other statements and in their conditions.
        { "f x\n  requires y", 2, 3, BetweenHead, "assert" },
        { "f x\n  requires\n    y", 2, 3, BetweenHead, "" },
        { "if p a\n  requires b then c", 2, 3, BetweenHead, "" },
        { "if a then f x\n  requires b\nelse c", 2, 3, BetweenHead, "" },
        { "if a then b\nelse f x\n  requires b", 3, 3, BetweenHead, "" },
        { "match f x\n  requires b with | _ -> 1", 2, 3, BetweenHead, "" },
        { "match x with\n| A -> f x\n    requires b", 3, 5, BetweenHead, "" },
        { "match x with\n| A when p x\n    requires b -> 1", 3, 5, BetweenHead, "" },
        { "try f x\n  requires b\nwith | _ -> 1", 2, 3, BetweenHead, "" },
        { "fun x\n  requires b -> 1", 2, 3, BetweenHead, "" },
        { "x <- f y\n  requires b", 2, 3, BetweenHead, "" },
        { "assert p x\n  requires b", 2, 3, BetweenHead, "" },
        { "assume p x\n  requires b\n  because \"a\"", 2, 3, BetweenHead, "" },
        { "f x; requires y", 1, 6, BetweenHead, "" },
        { "open Math\n  requires b", 2, 3, BetweenHead, "" },
        { "uses net\n  requires b", 2, 3, BetweenHead, "" },
        { "f x\n  uses net", 2, 3, "'uses' line of a script stands before its first statement", "" },
        // In brackets.
        { "f (g x\n   requires b)", 2, 4, BetweenHead, "" },
        { "f (\n  requires b)", 2, 3, BetweenHead, "" },
        { "f (fun x -> g x\n   requires b)", 2, 4, BetweenHead, "" },
        { "[f a\n requires b]", 2, 2, BetweenHead, "" },
        { "xs[f a\n requires b]", 2, 2, BetweenHead, "" },
        { "{ a = f 1\n    requires b }", 2, 5, BetweenHead, "" },
        { "{ a = f 1\n  requires b }", 2, 3, BetweenHead, "" },
        { "{ f a\n  requires b }", 2, 3, BetweenHead, "" },
        { "$\"{f a\n requires b}\"", 2, 2, BetweenHead, "" },
        // In and behind types.
        { "let f (g: a -> b where p self uses net) = 1",
          1,
          31,
          "'uses' comes before 'where'",
          "uses net where" },
        { "let f (g: a -> b where p self\n  uses net) = 1", 2, 3, "'uses' comes before 'where'", "" },
        { "let f x: a -> b where p self uses net = 1", 1, 30, "'uses' comes before 'where'", "" },
        { "type T = a -> b where p self uses net", 1, 30, "'uses' comes before 'where'", "" },
        { "let f (x: i64 where p x requires y) = 1", 1, 25, BetweenHead, "" },
        { "let f (x: i64\n  requires y) = 1", 1, 14, "expected ')' to close the '(' at 1:7", "" },
        { "type T = i64 where p self\n  requires y", 2, 3, BetweenHead, "" },
        { "type T = { a: i64\n           requires y }", 2, 12, BetweenHead, "" },
        { "type T = { a: i64 where p a\n             requires y }", 2, 14, BetweenHead, "" },
        { "type T =\n    | A of i64\n    requires y", 3, 5, BetweenHead, "" },
        // In modules.
        { "module M =\n    let a = f 1\n      ensures b\n    let c = 1", 3, 7, BeforeEqual, "" },
        { "module M =\n    let a = f 1\n    ensures b\n    let c = 1", 3, 5, "'ensures' stands between", "" },
        { "module M\n    requires b\n  =\n    let c = 1", 2, 5, BetweenHead, "" },
        // Something else is missing in front of a clause that stands right.
        { "let f x\n    requires (x > 0\n    ensures y\n  = 1",
          2,
          20,
          "expected ')' to close the '(' at 2:14, but found the end of the line",
          "" },
        { "let f x\n    requires\n    ensures y\n  = 1",
          2,
          13,
          "expected an expression after 'requires'",
          "" },
        { "let f x\n    requires x >\n    ensures y\n  = 1", 2, 17, "expected an expression after '>'", "" },
        { "while a do\n    invariant x >\n    decreases y\n    b",
          2,
          18,
          "expected an expression after '>'",
          "" },
        { "let f x:\n    requires y\n  = 1", 1, 9, "expected a type, but found the end of the line", "" },
        { "let f x\n    requires xs |>\n    ensures p\n  = 1",
          2,
          19,
          "expected an expression after '|>'",
          "" },
        { "while a do\n    invariant xs |>\n    decreases x\n    b",
          2,
          20,
          "expected an expression after '|>'",
          "" },
        { "let f x = xs |>\n  ensures x", 2, 3, "'ensures' stands between", "" },
        // Behind an operator in a condition.
        { "let f x\n    requires x > 0 && ensures y\n  = 1", 2, 23, StartsLine, "finish the condition" },
        { "let f x\n    requires x > 0 && !ensures y\n  = 1", 2, 24, StartsLine, "" },
        { "let f x\n    requires xs |> ensures y\n  = 1", 2, 20, StartsLine, "" },
        { "let f x\n    requires ensures y\n  = 1", 2, 14, StartsLine, "" },
        { "while p && invariant q do\n    b", 1, 12, "'invariant' starts a line of its own", "" },
        { "for x in xs @ invariant q do\n    b", 1, 15, "'invariant' starts a line of its own", "" },
        { "while a do\n    invariant p && decreases y\n    b", 2, 20, "'decreases' starts a line", "" },
        { "type T = i64 where a && ensures b", 1, 25, StartsLine, "" },
        { "let f (x: i64 where a || ensures b) = 1", 1, 26, StartsLine, "" },
        // Two conditions.
        { "type T = i64 where a > 0 where b",
          1,
          26,
          "there is already a condition",
          "join conditions with '&&'" },
        { "type T = i64\n  where a\n  where b", 3, 3, "there is already a condition", "'&&'" },
        { "let f (x: i64 where p x where -x < 1) = 1", 1, 25, "there is already a condition", "'&&'" },
        { "let f x: i64 where p x where b = 1", 1, 24, "there is already a condition", "'&&'" },
        { "type T = { a: i64 } where p a where b", 1, 31, "there is already a condition", "'&&'" },
    })));
}

TEST_CASE("A clause on a line of its own never gets lost", "[frontend][parser]")
{
    // Wherever the line is put into a program, it is read as a clause, or it is an error.
    auto const word = GENERATE(std::string_view { "uses" }, "requires", "ensures", "invariant", "decreases");
    auto const column = GENERATE(std::size_t { 0 }, 2, 4, 8, 12, 16);
    auto const operand = GENERATE(std::string_view { " qq" }, " -qq", "\n                  qq");
    auto const clause = std::format("{}{}{}\n", std::string(column, ' '), word, operand);
    auto const printed = std::format("({} {}", word, operand.contains('-') ? "(- qq)" : "qq");
    for (auto const program: Programs)
    {
        auto lineStart = std::size_t { 0 };
        while (lineStart < program.size())
        {
            auto source = std::string { program };
            source.insert(lineStart, clause);
            auto const result = parsed(source);
            auto const text = print(result.file);
            // In a comment, it is just text.
            if (result.diagnostics.empty() && text.contains(word) && !text.contains(printed))
            {
                CAPTURE(source, text);
                FAIL_CHECK("the clause got lost");
            }
            lineStart = program.find('\n', lineStart) + 1;
        }
    }
    SUCCEED();
}

TEST_CASE("A clause below an open expression never gets lost", "[frontend][parser]")
{
    // Something is missing at the end of the line above, and the clause must not take its place.
    auto const ending = GENERATE(from_range(LineEndings));
    auto const& [before, clause, after] = GENERATE(values<std::array<std::string_view, 3>>({
        { "let f x\n    requires xs", "\n    ensures qq", "\n  = 1" },
        { "let f x\n    requires (xs", "\n    ensures qq", ")\n  = 1" },
        { "while a do\n    invariant xs", "\n    decreases qq", "\n    b" },
        { "while xs", "\n    invariant qq", "\n  do\n    b" },
        { "let f x = xs", "\n    ensures qq", "" },
        { "let f x =\n    xs", "\n    ensures qq", "\n    y" },
        { "type T = i64 where xs", "\n    requires qq", "" },
    }));
    auto const source = std::format("{} {}{}{}", before, ending, clause, after);
    CAPTURE(source);
    CHECK(!losesClause(source, clause.substr(clause.find_first_not_of("\n "))));
}

TEST_CASE("A clause put into a changed program never gets lost", "[frontend][parser]")
{
    constexpr auto Rounds = 3000;
    constexpr auto Words =
        std::to_array<std::string_view>({ "uses", "requires", "ensures", "invariant", "decreases" });
    auto random = Random { .state = 20'261'223 };
    auto const below = [&](std::size_t bound) {
        return random.next() % bound;
    };

    for ([[maybe_unused]] auto const round: std::views::iota(0, Rounds))
    {
        auto lines = std::vector<std::string> {};
        for (auto const line: std::views::split(ClausePrograms[below(ClausePrograms.size())], '\n'))
            lines.emplace_back(line.begin(), line.end());
        // Lines end with an operator or open bracket, or change their indentation.
        for ([[maybe_unused]] auto const change: std::views::iota(std::size_t { 0 }, below(3)))
        {
            auto& line = lines[below(lines.size())];
            if (below(3) == 0)
                line.insert(0, below(6), ' ');
            else
                line.append(" ").append(LineEndings[below(LineEndings.size())]);
        }
        auto const word = Words[below(Words.size())];
        auto const position = below(lines.size() + 1);
        auto const clause = std::format("{} qq", word);
        // Half of the clauses stand in the column of the line below.
        auto const isAligned = position < lines.size() && below(2) == 0;
        auto const column =
            isAligned ? std::min(lines[position].find_first_not_of(' '), lines[position].size()) : below(17);
        lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(position),
                     std::string(column, ' ') + clause);

        auto source = std::string {};
        for (auto const& line: lines)
            source.append(line).append("\n");
        if (losesClause(source, clause))
        {
            CAPTURE(source);
            FAIL_CHECK("the clause got lost");
        }
    }
    SUCCEED();
}

TEST_CASE("Mistakes in modules, properties and other declarations", "[frontend][parser]")
{
    checkMistake(GENERATE(values<Mistake>({
        { "export X", 1, 1, "'export' is not available in files", "let export" },
        { "let export f x = x", 1, 12, "functions cannot be exported to the environment", "" },
        { "let export rec f = x", 1, 16, "functions cannot be exported to the environment", "" },
        { "f x\nuses net\ng", 2, 1, "the 'uses' line of a script stands before its first statement", "" },
        { " uses net\n g", 1, 2, "the 'uses' line of a script stands before its first statement", "" },
        { "let f x =\n    requires x > 0\n    x", 2, 5, "'requires' stands between", "assert" },
        { "while a do\n    b\n    invariant c", 3, 5, "'invariant' stands at the start of the body", "" },
        { "module Math =\n    let a = 1\n    print a\nf", 3, 5, "a module contains only definitions", "" },
        { "module Math = 1", 1, 15, "a module contains only definitions", "" },
        { "module Math\nf", 1, 12, "expected '=' after the name in the 'module' at 1:1", "" },
        { "module Math =\nf", 1, 14, "expected a body after the '=' of the 'module' at 1:1", "" },
        { "open Math with a", 1, 16, "expected names in parentheses", "open Math with (square, cube)" },
        { "open Math with ()", 1, 17, "expected a name, but found ')'", "" },
        { "open Math with (a", 1, 18, "expected ')' to close the '(' at 1:16", "" },
        { "let X with 1", 1, 12, "expected 'get' or 'set' in the property of the 'let' at 1:1", "" },
        { "let X with get x = 1", 1, 12, "'get' has one parameter", "get ()" },
        { "let X with set = 1", 1, 12, "'set' has one parameter", "set (v)" },
        { "let X with get () = 1 and get () = 2", 1, 27, "the property already has a 'get'", "" },
        { "let mut X with get () = 1", 1, 9, "a property cannot be 'mut'", "" },
        { "assume x > 0", 1, 13, "expected 'because' after the condition of the 'assume' at 1:1", "reason" },
        { "assume x because y", 1, 18, "expected a reason in quotes after 'because'", "" },
        { "open-json \"f\" as { name: str }", 1, 15, "only available at the prompt", "" },
        { "let r = open-json \"f\" as Row", 1, 23, "only available at the prompt", "" },
        { "f x |> g as Row |> h", 1, 10, "only available at the prompt", "" },
        { "x | from-json as Row", 1, 3, "only available at the prompt", "'|>'" },
        { "f (open-csv \"f\" as Row)", 1, 17, "only available at the prompt", "" },
        { "import M as N", 1, 10, "'as' is not available in 'import'", "open M with (…)" },
        { "import A.B as N", 1, 12, "'as' is not available in 'import'", "the full name" },
        { "open M as N", 1, 8, "'as' is not available in 'open'", "open M with (…)" },
        { "assert x = 1", 1, 10, "expected the end of the statement, but found '='", "" },
    })));
}

TEST_CASE("The parser goes on after an error", "[frontend][parser]")
{
    auto const* const broken = GENERATE("let f x = (x + 1",
                                        "let f x =",
                                        "let f x = x +",
                                        "let f x =\n    if x then\n    2",
                                        "let f x = [1; 2",
                                        "let f x = { a = 1",
                                        "let f x = $\"a{x",
                                        "let f x = $\"a{x \"",
                                        "let f x = \"a $(b",
                                        "let f x = $((1 + 2",
                                        "let f x = 'a",
                                        "let f x = \"a",
                                        "let f x = (\n    1 +\n)",
                                        "let f x =\n    match x with\n    | 1 = 2\n    | 3 -> 4");
    auto const source = std::string { broken } + "\nlet g y = y + 1\ng 2\n";
    auto const result = parsed(source);
    CAPTURE(source, shown(result, source), print(result.file));
    CHECK(result.diagnostics.size() == 1);
    REQUIRE(result.file.statements.size() == 3);
    // What could be read of the broken function is there, so its name is known.
    auto const& function = std::get<Let>(result.file.statements.front()->node).bindings.front();
    CHECK(std::get<NamePattern>(function.target->node).name == "f");
    CHECK_THAT(print(result.file), Catch::Matchers::EndsWith("(let g (y) (+ y 1))\n(call g 2)"));
}

TEST_CASE("The parser goes on after an error in a module", "[frontend][parser]")
{
    auto const* const broken =
        GENERATE("let f x = (x + 1",
                 "let f x =",
                 "let f x = x +",
                 "let f x =\n            if x then\n            2",
                 "let f x = [1; 2",
                 "let f x = { a = 1",
                 "let f x = $\"a{x \"",
                 "let f x = 'a",
                 "let f x = \"a",
                 "let f x = 1 )",
                 "let f x = 1\n          ensures x",
                 "let f x =\n            match x with\n            | 1 = 2\n            | 3 -> 4",
                 "type T = i64",
                 "let f x = 1\n      ensures x",
                 "let f x = 1\n      f x",
                 "print 1",
                 "import Math )",
                 "module C =\n            let = 1");
    // At the start, in the middle and at the end of the inner module.
    auto const [before, after] = GENERATE(values<std::pair<std::string_view, std::string_view>>({
        { "", "        let g = 1\n        let h = 2\n" },
        { "        let g = 1\n", "        (* a\n comment *)\n\n        let h = 2\n" },
        { "        let g = 1\n        let h = 2\n", "" },
    }));
    auto const source = std::format(
        "module A =\n    module B =\n{}        {}\n{}    let i = 3\nlet j = 4\n", before, broken, after);
    auto const result = parsed(source);
    CAPTURE(source, shown(result, source), print(result.file));
    CHECK(result.diagnostics.size() == 1);
    CHECK(isSound(result.file));
    CHECK(result.file.statements.size() == 2);
    auto const printed = print(result.file);
    CHECK_THAT(printed, Catch::Matchers::StartsWith("(module A (block (module B (block "));
    CHECK_THAT(printed, ContainsSubstring("(let g 1)"));
    CHECK_THAT(printed, ContainsSubstring("(let h 2)"));
    CHECK_THAT(printed, Catch::Matchers::EndsWith(")) (let i 3)))\n(let j 4)"));
}

TEST_CASE("Each mistake in a module is reported", "[frontend][parser]")
{
    auto const* const source = "module A =\n"
                               "    let a = )\n"
                               "    let b = 1\n"
                               "    print b\n"
                               "    module B =\n"
                               "        let c = 1 1 )\n"
                               "        let d = (\n"
                               "    let e = return 1\n"
                               "f )\n";
    auto const result = parsed(source);
    auto lines = std::vector<uint32_t> {};
    for (auto const& diagnostic: result.diagnostics)
        lines.push_back(diagnostic.range.line);
    CAPTURE(shown(result, source));
    CHECK(lines == std::vector<uint32_t> { 2, 4, 6, 7, 8, 9 });
}

TEST_CASE("Each mistake is reported once", "[frontend][parser]")
{
    auto const* const source = "let a = \"$x\" + \"$y\"\n"
                               "let b = (1\n"
                               "let c = return 1\n"
                               "let d = 1 1 )\n";
    auto const result = parsed(source);
    auto lines = std::vector<uint32_t> {};
    for (auto const& diagnostic: result.diagnostics)
        lines.push_back(diagnostic.range.line);
    CAPTURE(shown(result, source));
    CHECK(lines == std::vector<uint32_t> { 1, 1, 2, 3, 4 });
}

TEST_CASE("Nesting has a limit", "[frontend][parser]")
{
    constexpr auto Many = std::size_t { 10'000 };
    auto const source = GENERATE_COPY(repeated("(", Many),
                                      "1" + repeated(" + 1", Many),
                                      "1" + repeated(" :: 1", Many),
                                      "x" + repeated("?", Many),
                                      "x" + repeated(".a", Many),
                                      "x" + repeated("[0]", Many),
                                      repeated("!", Many) + "x",
                                      repeated("- ", Many) + "x",
                                      repeated("[", Many),
                                      repeated("{ ", Many),
                                      repeated("fun x -> ", Many) + "x",
                                      repeated("ref ", Many) + "x",
                                      repeated("match x with | _ -> ", Many) + "x",
                                      repeated("lazy ", Many) + "x",
                                      repeated("& a (", Many),
                                      repeated("(& a | (", Many) + "x",
                                      repeated("& a ...(", Many),
                                      repeated("(& { A = ", Many) + "x",
                                      repeated("f ?| ", Many) + "x",
                                      repeated("let x = ", Many) + "x",
                                      repeated("let x = 1 in ", Many) + "x",
                                      repeated("while a do ", Many) + "x",
                                      repeated("if a then ", Many) + "x",
                                      "if a then b" + repeated(" elif a then b", Many) + " else c",
                                      "$\"" + repeated("{x}", Many) + "\"",
                                      "let " + repeated("(", Many),
                                      "let " + repeated("Some ", Many) + "x = 1",
                                      "match x with | " + repeated("Some ", Many) + "x -> 1",
                                      "[" + repeated("for x in y -> ", Many) + "x]");
    auto const result = parsed(source + "\nlet ok = 1");
    CAPTURE(source.substr(0, 40));
    REQUIRE(result.diagnostics.size() == 1);
    CHECK_THAT(result.diagnostics.front().message,
               ContainsSubstring("nested too deeply, split this expression"));
    REQUIRE(result.file.statements.size() == 2);
    CHECK(isSound(result.file));
}

TEST_CASE("Nesting below the limit is accepted", "[frontend][parser]")
{
    constexpr auto Levels = std::size_t { 250 };
    auto const source = GENERATE_COPY(repeated("(", Levels) + "x" + repeated(")", Levels),
                                      "1" + repeated(" + 1", Levels),
                                      repeated("if a then ", Levels) + "x",
                                      "if a then b" + repeated(" elif a then b", Levels) + " else c",
                                      repeated("fun x -> ", Levels) + "x");
    auto const result = parsed(source);
    CAPTURE(source);
    CHECK_THAT(shown(result, source), IsEmpty());
    CHECK(isSound(result.file));
}

TEST_CASE("What is flat has no limit", "[frontend][parser]")
{
    constexpr auto Many = std::size_t { 10'000 };
    auto const source = GENERATE_COPY("[" + repeated("1; ", Many) + "]",
                                      "let f x =\n" + repeated("    g x\n", Many),
                                      repeated("x\n", Many),
                                      "f" + repeated(" x", Many),
                                      "& a" + repeated(" b 'c' \"d\" (e) $\"{f}\"", Many),
                                      "& a" + repeated(" | b (c)", Many),
                                      "& a" + repeated(" > b", Many),
                                      "& a " + repeated("b'c'\"d\"", Many),
                                      "& a " + repeated("[*{,", Many),
                                      "{ " + repeated("a = 1; ", Many) + "}",
                                      "match x with" + repeated("\n| 1 -> 2", Many));
    CHECK_THAT(parsed(source).diagnostics, IsEmpty());
}

TEST_CASE("The sample programs have no mistakes", "[frontend][parser]")
{
    for (auto const program: Programs)
    {
        CAPTURE(program);
        CHECK_THAT(shown(parsed(program), program), IsEmpty());
    }
}

TEST_CASE("A program can end anywhere", "[frontend][parser]")
{
    for (auto const program: Programs)
        for (auto const length: std::views::iota(std::size_t { 0 }, program.size()))
            // A program that ends early has one mistake, at its end, or none.
            if (auto const source = std::string { program.substr(0, length) }; checkRobust(source) > 1)
            {
                CAPTURE(source, shown(parsed(source), source));
                FAIL_CHECK("more than one error");
            }
}

TEST_CASE("Changed programs do no harm", "[frontend][parser]")
{
    constexpr auto Rounds = 3000;
    constexpr auto MostChanges = 4;
    constexpr auto Pieces = std::to_array<std::string_view>({
        "(",
        ")",
        "[",
        "]",
        "{",
        "}",
        "\"",
        "'",
        "$\"",
        "`",
        "$(",
        "$((",
        "(*",
        "*)",
        "\n",
        "\t",
        "\\",
        "|",
        "->",
        "=",
        "let ",
        ";",
        " in ",
        "&",
        "\r",
        "#",
        "..",
        "?|",
        "-1",
        "\xFF",
        "~",
        "$x",
        "<(",
        "\0",
        ",",
        "0x",
        "@",
        "::",
        "\n)",
        " if ",
        "//",
        "<<-",
        "_",
        ">(",
        "\n| ",
        "\u202E",
        "\u201C",
        "\u200B",
        " ref ",
        "\n|> ",
        "\n  || ",
        "\nelse ",
        " match x with | _ -> ",
        "'a",
        "<",
        ">>",
        ">=",
        ": list<",
        " where ",
        " uses ",
        "\n    requires ",
        "\n        invariant ",
        "type T = ",
        "\nmodule M =\n",
        " as ",
        " of ",
        " because ",
        " assert ",
        "& ",
        "\n& a ",
        " 2>",
        "&>",
        "...",
        "*",
        "{,",
        "\n    | ",
        "&&",
        "~/",
    });
    auto random = Random { .state = 20'261'223 };
    auto const below = [&](std::size_t bound) {
        return random.next() % bound;
    };

    for ([[maybe_unused]] auto const round: std::views::iota(0, Rounds))
    {
        auto source = std::string { Programs[below(Programs.size())] };
        for ([[maybe_unused]] auto const change: std::views::iota(std::size_t { 0 }, 1 + below(MostChanges)))
        {
            auto const position = below(source.size() + 1);
            auto const piece = Pieces[below(Pieces.size())];
            auto const length = std::min(below(12), source.size() - position);
            switch (below(4))
            {
                case 0: source.insert(position, piece); break;
                case 1: source.erase(position, length); break;
                case 2: source.replace(position, length, piece); break;
                default: source.insert(position, source.substr(below(source.size() + 1), 40)); break;
            }
        }
        checkRobust(source);
    }
}

TEST_CASE("Random bytes do no harm", "[frontend][parser]")
{
    constexpr auto Rounds = 300;
    constexpr auto Length = 200;
    auto random = Random { .state = 42 };
    for ([[maybe_unused]] auto const round: std::views::iota(0, Rounds))
    {
        auto source = std::string {};
        for ([[maybe_unused]] auto const index: std::views::iota(0, Length))
            source += static_cast<char>((random.next() >> 8) & 0xFF);
        checkRobust(source);
    }
}

TEST_CASE("The time to read a file grows with its size only", "[frontend][parser]")
{
    // Each of these makes a parser slow that looks at the rest of the file for every mistake.
    constexpr auto Many = std::size_t { 20'000 };
    auto const line = GENERATE(as<std::string_view> {},
                               "\"$(\n",
                               "$\"{\n",
                               "$\"{\"\n",
                               "'\n",
                               "f (\n",
                               "(* a\n",
                               "f )\n",
                               "x `\n",
                               "let f = (\n",
                               "aaaaaaaaaa ",
                               "(* a *) x ",
                               "(* a\n *) x ",
                               "f // \u202E\n",
                               "& a \"b\" 'c' (d) $\"{e}\" ",
                               "& a \"\n",
                               "& a '\n",
                               "& a (\n",
                               "& a (* b\n",
                               "& a ` $\n",
                               "(& a) ",
                               "{,",
                               "& a [{,");
    checkRobust(repeated(line, Many));
}
